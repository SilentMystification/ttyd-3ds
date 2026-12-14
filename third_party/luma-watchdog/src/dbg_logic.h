/* ctrdk-loader (GPLv3). Part of the modified Luma3DS build in third_party/luma-watchdog: MODIFIED VERSION, NOT the
   original Luma3DS; do not report problems with it to the Luma3DS authors. See LICENSE-GPLv3.

   The logic of debug.ctrdkmod, written against a small environment so that the host self-test runs the very same
   code on a synthetic FCRAM image. Design: docs/archive/ARM9_COPROCESSOR_DESIGN.md sections 3, 4, 5; protocol:
   libs/ctr-devkit/include/ctrdk/arm9link_proto.h (include it before this file).

   The includer must define these macros before including this file:
     A9_LOAD32(a)      read a word at the ARM9-visible physical address a (FCRAM or anything else)
     A9_STORE32(a,v)   write a word
     A9_INVAL(a,n)     invalidate the D-cache lines covering [a, a+n) (rule: before every read of game data)
     A9_CLEAN(a,n)     clean (write back) the D-cache lines covering [a, a+n)
     A9_DRAIN()        drain the write buffer (after writes, before a following dependent write)
     A9_NOW16()        timer 2 value: free running 16 bit counter, DBG_T2_PER_MS ticks per millisecond
     A9_FLUSH_ALL()    clean the whole D-cache + drain
     A9_REBOOT()       MCU reboot request; returns only if it failed
   Cache rule: ARM9 data writes into the block are word stores to lines that were just invalidated. The ARM946
   D-cache allocates on read miss only, so such a store goes to memory through the write buffer and never leaves a
   dirty line that could later overwrite the game's own words in the same 32 byte line (T: verify on the console).
   Reads of game data always invalidate first.

   Mirror rule (ARM11 client, arm9link-client): the game-side cache clean of a line can write back a STALE copy of a word
   the ARM9 wrote into the same line (the in-ring line holds the game's head and the ARM9's tail, the out-ring line the
   reverse, req_seq and ack_seq share a line). So the ARM9 never reads one of its own fields back from the block: the
   in-ring tail, the out-ring head and drop count, ack_seq, ack_result and every status word are kept in ARM9 RAM (DbgState)
   and the block holds write-only MIRRORS that dbgMirror rewrites on every tick (invalidate the line, store, clean). */
#ifndef DBG_LOGIC_H
#define DBG_LOGIC_H

#include <stddef.h>
#include <stdint.h>

#if !defined(A9_LOAD32) || !defined(A9_CLEAN)
#error "dbg_logic.h needs the A9_* environment macros"
#endif

#ifndef DBG_HIST_BYTES
#define DBG_HIST_BYTES      (128u * 1024u)        /* history ring in the module's ARM9 RAM; power of two */
#endif
#define DBG_T2_PER_MS       1047u
#define DBG_MOD_VERSION     0x00010000u
#define DBG_US_MUL          16019311u              /* round(1e6 * 2^32 / 268111856): ARM11 ticks -> microseconds */
#define DBG_DEFAULT_HANG_MS 3000u
#define DBG_MIN_HANG_MS     500u
#define DBG_MAX_HANG_MS     600000u
#define DBG_DUMP_BASE       0x25000000u
#ifndef DBG_DUMP_CRASH_MAX
#define DBG_DUMP_CRASH_MAX  0x10000u
#endif
#ifndef DBG_DUMP_HIST_MAX
#define DBG_DUMP_HIST_MAX   0x20000u
#endif
#define DBG_GUARD_MAX       8192u
#define DBG_SCAN_PAGES_STEP 16u                    /* pages scanned between two clock reads */
#define DBG_SCAN_PAUSE_MS   1000u                  /* wait between two scan passes that found nothing */
#define DBG_GUARD_PAUSE_MS  100u
#define DBG_DRAIN_BYTES     8192u                  /* in-ring bytes drained per idle call at most */
#define DBG_XFER_WORDS      1024u                  /* 4 KB bounce buffer */
#define DBG_OUT_CHUNK       4088u                  /* history bytes per A9L_R_HISTORY record */

typedef uint32_t __attribute__((may_alias)) dbg_u32a;

/* The Luma v13.5 exception dump header (arm9/source/types.h ExceptionDumpHeader), field for field. */
typedef struct {
    uint32_t magic[2];
    uint16_t versionMinor, versionMajor;
    uint16_t processor, core;
    uint32_t type;
    uint32_t totalSize;
    uint32_t registerDumpSize;
    uint32_t codeDumpSize;
    uint32_t stackDumpSize;
    uint32_t additionalDataSize;
} DbgLumaDumpHdr;

#define DBG_LUMA_MAGIC0 0xDEADC0DEu
#define DBG_LUMA_MAGIC1 0xDEADCAFEu
#define DBG_LUMA_REGS   17u                        /* R0-R15, CPSR: what Luma's ARM9 handler dumps (4 * 17 bytes) */

typedef struct {
    uint32_t regOff, extraOff, blockOff, crashOff, histOff, total;   /* byte offsets from the dump base */
    uint32_t crashBytes, histBytes;
} DbgDumpLayout;

typedef struct {
    uint32_t last[A9L_HEARTBEATS];
    uint32_t chg[A9L_HEARTBEATS];
} DbgHang;

typedef struct {
    /* environment */
    const CtrdkApi *api;
    uint32_t fcramLo, fcramHi;
    /* clock */
    uint16_t t16, idleBudgetTicks;
    uint32_t acc, ms, idleT0;
    /* attach */
    uint32_t block, gen, hint;
    uint32_t scanNext, scanWaitUntil, scanPasses, attaches;
    /* cached ARM9-written fields (written only on change) */
    uint32_t slot, aliveCount, idleUsRep, flagsSeen, hangLimitSeen;
    /* private truth of the fields the ARM9 owns (the block only mirrors them) */
    uint32_t ackSeq, ackResult, outDropped, gBadIdx, gBadVal;
    /* liveness */
    DbgHang hang;
    uint32_t hangSeen, testUntil, dumped;
    /* idle accounting */
    uint32_t idleCalls, idleTicksAcc, idleSecStart, tickCalls;
    /* in-ring */
    uint32_t inTail, inErrors, inRecords, outHead;     /* inTail / outHead: private indexes, never read back */
    /* history ring */
    uint32_t hHead, hTail;
    /* statistics */
    A9lStats st;
    uint32_t stStartMs;
    /* request in progress */
    uint32_t rqActive, rqSeq, rqOp, rqWant, rqPos, rqSub, rqSent, rqPhase;
    /* guard scan */
    uint32_t gSeq, gNext, gBad, gWaitUntil, gPasses;
    /* buffers */
    uint32_t blk[sizeof(A9lBlock) / 4];
    uint32_t xfer[DBG_XFER_WORDS];
    uint8_t hist[DBG_HIST_BYTES] __attribute__((aligned(8)));
} DbgState;

#define DBG_BF(b, f) ((b) + (uint32_t)offsetof(A9lBlock, f))
#define DBG_RF(b, f) ((b) + (uint32_t)offsetof(A9lRing, f))

/* ---- memory access ---- */
static inline uint32_t dbgRd(uint32_t a) { A9_INVAL(a, 4); return A9_LOAD32(a); }
static inline void dbgWr(uint32_t a, uint32_t v) { A9_INVAL(a, 4); A9_STORE32(a, v); A9_CLEAN(a, 4); }

static inline void dbgCopyIn(uint32_t *dst, uint32_t phys, uint32_t n)       /* FCRAM -> ARM9 RAM, n multiple of 4 */
{
    A9_INVAL(phys, n);
    for(uint32_t i = 0; i < n / 4; i++) dst[i] = A9_LOAD32(phys + 4 * i);
}

static inline void dbgCopyOut(uint32_t phys, const uint32_t *src, uint32_t n) /* ARM9 RAM -> FCRAM */
{
    A9_INVAL(phys, n);
    for(uint32_t i = 0; i < n / 4; i++) A9_STORE32(phys + 4 * i, src[i]);
    A9_DRAIN();
}

static inline int dbgInFcram(const DbgState *s, uint32_t a, uint32_t n)
{
    return (a & 3) == 0 && a >= s->fcramLo && a < s->fcramHi && n <= s->fcramHi - a;
}

/* memmove inside FCRAM through the bounce buffer */
static inline void dbgFcramMove(DbgState *s, uint32_t dst, uint32_t src, uint32_t n)
{
    if(dst == src || n == 0) return;
    uint32_t chunk = DBG_XFER_WORDS * 4;
    if(dst < src || dst >= src + n)
        for(uint32_t o = 0; o < n; o += chunk)
        {
            uint32_t c = n - o < chunk ? n - o : chunk;
            dbgCopyIn(s->xfer, src + o, c);
            dbgCopyOut(dst + o, s->xfer, c);
        }
    else
        for(uint32_t o = n; o > 0; )
        {
            uint32_t c = o < chunk ? o : chunk;
            o -= c;
            dbgCopyIn(s->xfer, src + o, c);
            dbgCopyOut(dst + o, s->xfer, c);
        }
}

/* ---- clock ---- */
static inline void dbgTime(DbgState *s)
{
    uint16_t now = (uint16_t)A9_NOW16();
    s->acc += (uint16_t)(now - s->t16);
    s->t16 = now;
    while(s->acc >= DBG_T2_PER_MS) { s->acc -= DBG_T2_PER_MS; s->ms++; }
}

static inline uint32_t dbgUsFromT2(uint32_t ticks) { return (ticks * 978u) >> 10; }   /* ticks * 0.955 */

static inline int dbgLeft(const DbgState *s)
{
    return (uint16_t)((uint16_t)A9_NOW16() - (uint16_t)s->idleT0) < s->idleBudgetTicks;
}

/* ---- statistics ---- */
static inline uint32_t dbgTicksToUs(uint32_t ticks) { return (uint32_t)(((uint64_t)ticks * DBG_US_MUL) >> 32); }
static inline uint32_t dbgUsToBin(uint32_t us)
{
    uint32_t b = (uint32_t)(((uint64_t)us * 4294968ull) >> 32);      /* us / 1000 for us < 6e6 */
    return b >= A9L_STATS_BINS ? A9L_STATS_BINS - 1 : b;
}

static inline void dbgStatsReset(DbgState *s)
{
    uint32_t *p = (uint32_t *)&s->st;
    for(uint32_t i = 0; i < sizeof(s->st) / 4; i++) p[i] = 0;
    s->stStartMs = s->ms;
}

/* rec = a whole A9L_R_FRAME record (header + u32 frame, u32 n, n durations); size already validated >= 16 */
static inline void dbgStatsFrame(DbgState *s, const uint32_t *rec, uint32_t sizeBytes)
{
    uint32_t n = rec[3];
    uint32_t avail = (sizeBytes - 16u) / 4u;
    if(n > avail) n = avail;
    if(n > A9L_STATS_STAGES) n = A9L_STATS_STAGES;
    if(n == 0) return;
    A9lStats *st = &s->st;
    for(uint32_t i = 0; i < n; i++)
    {
        uint32_t us = dbgTicksToUs(rec[4 + i]);
        st->stage_sum_us[i] += us;
        if(us > st->stage_max_us[i]) st->stage_max_us[i] = us;
    }
    uint32_t frameUs = dbgTicksToUs(rec[4]);
    st->frames++;
    st->frame_hist[dbgUsToBin(frameUs)]++;
    if(frameUs > st->max_us) st->max_us = frameUs;
}

/* percentile from the 1 ms histogram: bin index * 1000 + interpolation inside the bin (middle of the rank slot); the
   last bin (31 ms and more) answers max_us. 0 if no frame. */
static inline uint32_t dbgPct(const A9lStats *st, uint32_t pct)
{
    uint32_t total = 0;
    for(uint32_t b = 0; b < A9L_STATS_BINS; b++) total += st->frame_hist[b];
    if(total == 0) return 0;
    uint32_t rank = (total * pct + 99u) / 100u, cum = 0;
    if(rank == 0) rank = 1;
    for(uint32_t b = 0; b < A9L_STATS_BINS; b++)
    {
        uint32_t c = st->frame_hist[b];
        if(c == 0) continue;
        if(cum + c >= rank)
        {
            if(b == A9L_STATS_BINS - 1) return st->max_us;
            uint32_t within = rank - cum;
            return b * 1000u + ((2u * within - 1u) * 1000u) / (2u * c);
        }
        cum += c;
    }
    return st->max_us;
}

static inline void dbgStatsFinish(DbgState *s, A9lStats *out)
{
    *out = s->st;
    out->window_ms = s->ms - s->stStartMs;
    out->p50_us = dbgPct(&s->st, 50);
    out->p95_us = dbgPct(&s->st, 95);
    out->p99_us = dbgPct(&s->st, 99);
}

/* ---- history ring (ARM9 RAM). Records never wrap; PAD records and a tail gap < 8 bytes mark the ring end. ---- */
static inline uint32_t dbgHistFill(const DbgState *s) { return s->hHead - s->hTail; }

static inline void dbgHistReset(DbgState *s) { s->hHead = 0; s->hTail = 0; }

static inline uint32_t dbgHistWord(const DbgState *s, uint32_t pos, uint32_t k)    /* word k of the record at pos */
{
    return *(const dbg_u32a *)(s->hist + (pos & (DBG_HIST_BYTES - 1u)) + 4u * k);
}

/* size of the history entry at pos (a record, a PAD, or the < 8 byte tail gap); 0 = corrupt */
static inline uint32_t dbgHistEntry(const DbgState *s, uint32_t pos, uint32_t *type)
{
    uint32_t off = pos & (DBG_HIST_BYTES - 1u), rem = DBG_HIST_BYTES - off;
    if(rem < 8) { *type = A9L_R_PAD; return rem; }
    uint32_t w = dbgHistWord(s, pos, 0), sz = w >> 16;
    *type = w & 0xFFFFu;
    if(sz < 8 || (sz & 3) || sz > rem) return 0;
    return sz;
}

/* Drops the oldest entries until 'need' more bytes fit. */
static inline void dbgHistMakeRoom(DbgState *s, uint32_t need)
{
    while(DBG_HIST_BYTES - (s->hHead - s->hTail) < need && s->hHead != s->hTail)
    {
        uint32_t t, sz = dbgHistEntry(s, s->hTail, &t);
        if(sz == 0 || sz > s->hHead - s->hTail) { s->hTail = s->hHead; break; }   /* corrupt: drop all */
        s->hTail += sz;
    }
}

/* Appends one record (src = ARM9 RAM words, size bytes, multiple of 4, 8 <= size <= 65532). */
static inline void dbgHistPut(DbgState *s, const uint32_t *src, uint32_t size)
{
    uint32_t off = s->hHead & (DBG_HIST_BYTES - 1u), rem = DBG_HIST_BYTES - off, pad = 0;
    if(size > rem) pad = rem;
    dbgHistMakeRoom(s, size + pad);
    if(pad)
    {
        if(pad >= 8)
        {
            dbg_u32a *p = (dbg_u32a *)(s->hist + off);
            p[0] = (uint32_t)A9L_R_PAD | (pad << 16);
            p[1] = 0;
        }
        s->hHead += pad;
        off = 0;
    }
    dbg_u32a *d = (dbg_u32a *)(s->hist + off);
    for(uint32_t i = 0; i < size / 4; i++) d[i] = src[i];
    s->hHead += size;
}

/* Position of the first record boundary from which at most 'want' bytes (PAD included) remain to the head. */
static inline uint32_t dbgHistSeek(const DbgState *s, uint32_t want)
{
    uint32_t pos = s->hTail;
    while(s->hHead - pos > want)
    {
        uint32_t t, sz = dbgHistEntry(s, pos, &t);
        if(sz == 0 || sz > s->hHead - pos) return s->hHead;
        pos += sz;
    }
    return pos;
}

/* ---- block validation and attach ---- */
static inline int dbgBlockMagic(uint32_t phys)
{
    A9_INVAL(phys, 32);
    return A9_LOAD32(phys) == A9L_MAGIC0 && A9_LOAD32(phys + 4) == A9L_MAGIC1 && A9_LOAD32(phys + 8) == A9L_MAGIC2 &&
           A9_LOAD32(phys + 12) == A9L_MAGIC3 && A9_LOAD32(phys + 16) == ~A9L_MAGIC0 && A9_LOAD32(phys + 20) == ~A9L_MAGIC1 &&
           A9_LOAD32(phys + 24) == ~A9L_MAGIC2 && A9_LOAD32(phys + 28) == ~A9L_MAGIC3;
}

/* All 8 magic words, the major version, the size and the own physical address. false = not our block. */
static inline int dbgBlockValid(const DbgState *s, uint32_t phys)
{
    if(!dbgInFcram(s, phys, sizeof(A9lBlock)) || (phys & (A9L_BLOCK_ALIGN - 1u))) return 0;
    if(!dbgBlockMagic(phys)) return 0;
    uint32_t ver = dbgRd(DBG_BF(phys, version));
    if((ver >> 16) != A9L_VERSION_MAJOR) return 0;
    if(dbgRd(DBG_BF(phys, block_size)) < sizeof(A9lBlock)) return 0;
    return dbgRd(DBG_BF(phys, self_phys)) == phys;
}

static inline int dbgRingOk(const DbgState *s, uint32_t base)
{
    uint32_t phys = dbgRd(DBG_RF(base, phys)), size = dbgRd(DBG_RF(base, size));
    return size >= 4096u && size <= 0x1000000u && (size & (size - 1u)) == 0 && dbgInFcram(s, phys, size);
}

static inline void dbgHangInit(DbgHang *h, uint32_t nowMs)
{
    for(uint32_t i = 0; i < A9L_HEARTBEATS; i++) { h->last[i] = 0; h->chg[i] = nowMs; }
}

/* Hang decision: all USED heartbeats (non-zero; 0 = unused role) stale for more than limitMs, not paused. The caller
   has validated the magic. Updates the tracking. true = hang. */
static inline int dbgHangEval(DbgHang *h, uint32_t nowMs, const uint32_t *hb, uint32_t flags, uint32_t limitMs)
{
    if(limitMs == 0) limitMs = DBG_DEFAULT_HANG_MS;
    if(limitMs < DBG_MIN_HANG_MS) limitMs = DBG_MIN_HANG_MS;
    if(limitMs > DBG_MAX_HANG_MS) limitMs = DBG_MAX_HANG_MS;
    uint32_t used = 0, staleAll = 1;
    for(uint32_t i = 0; i < A9L_HEARTBEATS; i++)
    {
        if((flags & A9L_F_PAUSED) || hb[i] == 0) { h->last[i] = hb[i]; h->chg[i] = nowMs; continue; }
        used++;
        if(hb[i] != h->last[i]) { h->last[i] = hb[i]; h->chg[i] = nowMs; staleAll = 0; }
        else if(nowMs - h->chg[i] <= limitMs) staleAll = 0;
    }
    return (flags & A9L_F_PAUSED) ? 0 : (used != 0 && staleAll);
}

static inline void dbgAttach(DbgState *s, uint32_t phys)
{
    uint32_t gen = dbgRd(DBG_BF(phys, generation));
    int fresh = (s->gen != gen) || s->attaches == 0;
    s->block = phys;
    s->gen = gen;
    s->attaches++;
    s->hint = 0;
    dbgHangInit(&s->hang, s->ms);
    s->hangSeen = 0;
    s->rqActive = 0;
    if(fresh)
    {
        /* a new process: seed the private indexes from the GAME's fields (its head, its tail), never from our own mirrors */
        s->inTail = dbgRd(DBG_RF(DBG_BF(phys, in_ring), head));
        s->outHead = dbgRd(DBG_RF(DBG_BF(phys, out_ring), tail));
        s->ackSeq = 0;
        s->ackResult = 0;
        s->outDropped = 0;
        s->gBad = 0;
        s->gBadIdx = s->gBadVal = 0;
        s->aliveCount = 0;
        dbgHistReset(s);
        dbgStatsReset(s);
    }
    s->gSeq = 0xFFFFFFFFu;               /* force a guard rescan */
    /* module slot: the first free one or one that already says "debug" (the ids of other modules are theirs to write) */
    uint32_t pick = A9L_MAX_MODULES;
    for(uint32_t i = 0; i < A9L_MAX_MODULES; i++)
    {
        uint32_t id = dbgRd(DBG_BF(phys, module) + 16u * i);
        if(id == A9L_MOD_DEBUG) { pick = i; break; }
        if(id == 0 && pick == A9L_MAX_MODULES) pick = i;
    }
    s->slot = pick;
}

static inline void dbgDetach(DbgState *s)
{
    s->hint = s->block;                  /* look at the same address first on the next scan */
    s->block = 0;
    s->rqActive = 0;
    s->scanNext = s->fcramLo;
    s->scanWaitUntil = 0;
}

/* Scan slice: pages of 4 KB from scanNext. Returns after the budget, a find, or the end of a pass. */
static inline void dbgScanSlice(DbgState *s)
{
    if(s->hint)
    {
        uint32_t h = s->hint;
        s->hint = 0;
        if(dbgBlockValid(s, h)) { dbgAttach(s, h); return; }
    }
    if(s->ms < s->scanWaitUntil) return;
    if(s->scanNext < s->fcramLo || s->scanNext >= s->fcramHi) s->scanNext = s->fcramLo;
    while(dbgLeft(s))
    {
        for(uint32_t k = 0; k < DBG_SCAN_PAGES_STEP; k++)
        {
            uint32_t p = s->scanNext;
            if(p >= s->fcramHi) { s->scanPasses++; s->scanNext = s->fcramLo; s->scanWaitUntil = s->ms + DBG_SCAN_PAUSE_MS; return; }
            s->scanNext = p + A9L_BLOCK_ALIGN;
            if(dbgRd(p) == A9L_MAGIC0 && dbgBlockValid(s, p)) { dbgAttach(s, p); return; }
        }
    }
}

/* ---- ARM9 -> game fields: write-only mirrors of the private state ---- */
static inline uint32_t dbgAction(const DbgState *s)
{
    if(s->dumped) return A9L_ACT_DUMPED;
    if(s->gBad) return A9L_ACT_HEAP_BAD;
    if(s->hangSeen || s->ms < s->testUntil) return A9L_ACT_HANG_SEEN;
    return A9L_ACT_NONE;
}

/* module[].status of the debug module: bits 0-5 the game flags seen, 0x100 heap guard hit, 0x200 in-ring error seen, 0x400
   switched off by the dispatcher, bits 16-23 tick() budget overruns, bits 24-31 idle() budget overruns (saturating, counted
   by the ITCM dispatcher, read from its table). */
static inline uint32_t dbgModStatus(const DbgState *s)
{
    uint32_t v = (s->flagsSeen & 0x3Fu) | (s->gBad ? 0x100u : 0) | (s->inErrors ? 0x200u : 0);
    if(s->api->tab)
        for(uint32_t i = 0; i < s->api->tab->n && i < CTRDK_MAX_MODS; i++)
            if(s->api->tab->m[i].id == A9L_MOD_DEBUG)
            {
                uint32_t t = s->api->tab->m[i].tickOverruns, d = s->api->tab->m[i].idleOverruns;
                v |= (t > 255 ? 255u : t) << 16 | (d > 255 ? 255u : d) << 24 | (s->api->tab->m[i].dead ? 0x400u : 0);
            }
    return v;
}

/* Rewrites every ARM9-owned word of the block from the private state. Called on every tick (a stale line the game wrote
   back is repaired within 10 ms) and by the code paths that need a change to be seen at once. */
static inline void dbgMirror(DbgState *s)
{
    uint32_t b = s->block;
    dbgWr(DBG_BF(b, a9_version), s->api->loader_version);
    dbgWr(DBG_BF(b, a9_ticks_per_ms), DBG_T2_PER_MS);
    dbgWr(DBG_BF(b, a9_idle_us), s->idleUsRep);
    dbgWr(DBG_BF(b, a9_action), dbgAction(s));
    dbgWr(DBG_BF(b, a9_history_fill), dbgHistFill(s));
    dbgWr(DBG_BF(b, heap_bad_index), s->gBadIdx);
    dbgWr(DBG_BF(b, heap_bad_value), s->gBadVal);
    if(s->slot < A9L_MAX_MODULES)
    {
        uint32_t m = DBG_BF(b, module) + 16u * s->slot;
        dbgWr(m + 4, DBG_MOD_VERSION);
        dbgWr(m + 8, s->idleCalls);
        dbgWr(m + 12, dbgModStatus(s));
        dbgWr(m, A9L_MOD_DEBUG);                       /* id last: the client waits for it */
    }
    uint32_t in = DBG_BF(b, in_ring), out = DBG_BF(b, out_ring);
    dbgWr(DBG_RF(in, tail), s->inTail);
    dbgWr(DBG_RF(out, head), s->outHead);
    dbgWr(DBG_RF(out, dropped), s->outDropped);
    dbgWr(DBG_BF(b, ack_result), s->ackResult);
    dbgWr(DBG_BF(b, ack_seq), s->ackSeq);
    dbgWr(DBG_BF(b, a9_alive), s->aliveCount);         /* alive last: it advances only after the rest is there */
    A9_DRAIN();
}

/* ---- out-ring writer (ARM9 -> game) ---- */
/* Writes one record (type, tick, payload words). false = no room (counted in out_ring.dropped) or ring invalid. */
static inline int dbgOutPut(DbgState *s, uint32_t type, const uint32_t *payload, uint32_t nbytes)
{
    uint32_t ring = DBG_BF(s->block, out_ring);
    if(!dbgRingOk(s, ring) || (nbytes & 3) || nbytes > 65532u - 8u) return 0;
    uint32_t base = dbgRd(DBG_RF(ring, phys)), size = dbgRd(DBG_RF(ring, size));
    uint32_t tail = dbgRd(DBG_RF(ring, tail)), head = s->outHead, total = 8u + nbytes;     /* the game's reader index */
    uint32_t used = head - tail;
    if(used > size) return 0;                              /* the game's tail is garbage */
    uint32_t off = head & (size - 1u), rem = size - off, pad = total > rem ? rem : 0;
    if(size - used < total + pad)
    {
        s->outDropped++;
        dbgWr(DBG_RF(ring, dropped), s->outDropped);
        A9_DRAIN();
        return 0;
    }
    if(pad)
    {
        if(pad >= 8) { dbgWr(base + off, (uint32_t)A9L_R_PAD | (pad << 16)); dbgWr(base + off + 4, 0); }
        head += pad;
        off = 0;
    }
    uint32_t hdr[2];
    hdr[0] = (type & 0xFFFFu) | (total << 16);
    hdr[1] = (uint32_t)s->ms * DBG_T2_PER_MS;               /* low bits of a tick-like stamp (ARM9 ms) */
    dbgCopyOut(base + off, hdr, 8);
    if(nbytes) dbgCopyOut(base + off + 8, payload, nbytes);
    A9_DRAIN();                                             /* data before head */
    head += total;
    s->outHead = head;
    dbgWr(DBG_RF(ring, head), head);
    A9_DRAIN();
    return 1;
}

/* ---- in-ring drain ---- */
static inline void dbgDrain(DbgState *s, uint32_t flags)
{
    uint32_t ring = DBG_BF(s->block, in_ring);
    if(!dbgRingOk(s, ring)) return;
    uint32_t base = dbgRd(DBG_RF(ring, phys)), size = dbgRd(DBG_RF(ring, size));
    uint32_t head = dbgRd(DBG_RF(ring, head)), tail = s->inTail, budget = DBG_DRAIN_BYTES;
    uint32_t start = tail;
    if(head - tail > size) { s->inErrors++; tail = head; }  /* writer index nonsense: resync */
    while(tail != head && budget != 0 && dbgLeft(s))
    {
        uint32_t off = tail & (size - 1u), rem = size - off;
        if(rem < 8) { tail = (head - tail >= rem) ? tail + rem : head; continue; }     /* ring end gap: the writer skipped it */
        uint32_t w0 = dbgRd(base + off), type = w0 & 0xFFFFu, sz = w0 >> 16;
        if(sz < 8 || (sz & 3) || sz > rem || sz > head - tail)
        {
            s->inErrors++;
            tail = head;                                      /* corrupt record: drop what is left */
            break;
        }
        if(type != A9L_R_PAD)
        {
            int want = (flags & A9L_F_RECORDER) || ((flags & A9L_F_STATS) && type == A9L_R_FRAME);
            if(want && sz <= DBG_XFER_WORDS * 4u)
            {
                dbgCopyIn(s->xfer, base + off, sz);
                if(flags & A9L_F_RECORDER) dbgHistPut(s, s->xfer, sz);
                if((flags & A9L_F_STATS) && type == A9L_R_FRAME && sz >= 16) dbgStatsFrame(s, s->xfer, sz);
            }
            s->inRecords++;
        }
        tail += sz;
        budget = budget > sz ? budget - sz : 0;
    }
    if(tail != start)
    {
        s->inTail = tail;
        dbgWr(DBG_RF(ring, tail), tail);
        A9_DRAIN();
    }
}

/* ---- requests ---- */
static inline void dbgAck(DbgState *s, uint32_t result)
{
    s->ackResult = result;
    s->ackSeq = s->rqSeq;
    dbgWr(DBG_BF(s->block, ack_result), result);
    A9_DRAIN();
    dbgWr(DBG_BF(s->block, ack_seq), s->ackSeq);              /* ack_seq last */
    A9_DRAIN();
    s->rqActive = 0;
}

static inline void dbgRequests(DbgState *s)
{
    uint32_t b = s->block, seq = dbgRd(DBG_BF(b, req_seq));
    if(!s->rqActive)
    {
        if(seq == s->ackSeq) return;                              /* private ack_seq: the block copy may be a stale mirror */
        s->rqSeq = seq;
        s->rqOp = dbgRd(DBG_BF(b, req_op));
        s->rqWant = dbgRd(DBG_BF(b, req_arg));
        s->rqActive = 1;
        s->rqPhase = 0;
        s->rqSent = 0;
    }
    else if(seq != s->rqSeq) { s->rqActive = 0; return; }       /* superseded: start over next call */

    switch(s->rqOp)
    {
        case A9L_OP_TEST_HANG:
            s->testUntil = s->ms + 2000u;
            dbgAck(s, 1);
            break;
        case A9L_OP_STATS:
        {
            A9lStats out;
            dbgStatsFinish(s, &out);
            if(dbgOutPut(s, A9L_R_STATS, (const uint32_t *)&out, sizeof(out)))
            {
                dbgStatsReset(s);
                dbgAck(s, 1);
            }
            break;           /* ring full: try again in the next idle call */
        }
        case A9L_OP_HISTORY:
        {
            if(s->rqPhase == 0)
            {
                s->rqPos = dbgHistSeek(s, s->rqWant);
                s->rqSub = 0;
                s->rqPhase = 1;
            }
            while(s->rqPos != s->hHead && dbgLeft(s))
            {
                uint32_t used = 0, savePos = s->rqPos, saveSub = s->rqSub;
                uint32_t *out = s->xfer;
                while(s->rqPos != s->hHead && used < DBG_OUT_CHUNK)
                {
                    uint32_t t, sz = dbgHistEntry(s, s->rqPos, &t);
                    if(sz == 0 || sz > s->hHead - s->rqPos) { s->rqPos = s->hHead; break; }
                    if(t == A9L_R_PAD) { s->rqPos += sz; s->rqSub = 0; continue; }
                    uint32_t left = sz - s->rqSub, take = DBG_OUT_CHUNK - used;
                    if(take > left) take = left;
                    uint32_t from = (s->rqPos & (DBG_HIST_BYTES - 1u)) + s->rqSub;
                    const dbg_u32a *p = (const dbg_u32a *)(s->hist + from);
                    for(uint32_t i = 0; i < take / 4; i++) out[used / 4 + i] = p[i];
                    used += take;
                    s->rqSub += take;
                    if(s->rqSub == sz) { s->rqPos += sz; s->rqSub = 0; }
                }
                if(used == 0) break;
                if(!dbgOutPut(s, A9L_R_HISTORY, out, used))
                {
                    s->rqPos = savePos;                  /* out-ring full: resume at the same byte next idle call */
                    s->rqSub = saveSub;
                    return;
                }
                s->rqSent += used;
            }
            if(s->rqPos == s->hHead) dbgAck(s, s->rqSent);    /* else: the budget ended, continue next idle call */
            break;
        }
        default:
            dbgAck(s, 0xFFFFFFFFu);
            break;
    }
}

/* ---- heap guard table ---- */
static inline void dbgGuard(DbgState *s, uint32_t flags)
{
    if(!(flags & A9L_F_HEAPAUDIT)) return;
    uint32_t b = s->block, seq = dbgRd(DBG_BF(b, guard_seq));
    if(seq != s->gSeq) { s->gSeq = seq; s->gNext = 0; s->gBad = 0; s->gWaitUntil = 0; }
    if(s->ms < s->gWaitUntil) return;
    uint32_t tab = dbgRd(DBG_BF(b, guard_phys)), count = dbgRd(DBG_BF(b, guard_count));
    if(count > DBG_GUARD_MAX) count = DBG_GUARD_MAX;
    if(count == 0 || !dbgInFcram(s, tab, count * 8u)) { s->gWaitUntil = s->ms + DBG_GUARD_PAUSE_MS; return; }
    for(uint32_t k = 0; k < 32 && dbgLeft(s); k++)
    {
        if(s->gNext >= count) { s->gNext = 0; s->gPasses++; s->gWaitUntil = s->ms + DBG_GUARD_PAUSE_MS; return; }
        uint32_t i = s->gNext++;
        A9_INVAL(tab + 8u * i, 8);
        uint32_t addr = A9_LOAD32(tab + 8u * i), want = A9_LOAD32(tab + 8u * i + 4);
        if(!dbgInFcram(s, addr, 4)) continue;                     /* garbage entry: ignore */
        uint32_t have = dbgRd(addr);
        if(have != want && !s->gBad)
        {
            s->gBad = 1;
            s->gBadIdx = i;
            s->gBadVal = have;
            dbgWr(DBG_BF(b, heap_bad_index), i);
            dbgWr(DBG_BF(b, heap_bad_value), have);
            A9_DRAIN();
        }
    }
}

/* true for the words of A9lBlock that the ARM9 writes (and therefore never reads back): the a9_* status words, the
   module slot words except the shared id word, the in-ring tail, the out-ring head and drop count, ack_seq, ack_result. */
static inline int dbgOwnWord(uint32_t off)
{
    if(off >= offsetof(A9lBlock, a9_alive) && off < offsetof(A9lBlock, pad2)) return 1;
    if(off >= offsetof(A9lBlock, module) && off < offsetof(A9lBlock, in_ring)) return (off & 15u) != 0;
    if(off == offsetof(A9lBlock, in_ring) + offsetof(A9lRing, tail)) return 1;
    if(off == offsetof(A9lBlock, out_ring) + offsetof(A9lRing, head) || off == offsetof(A9lBlock, out_ring) + offsetof(A9lRing, dropped)) return 1;
    return off == offsetof(A9lBlock, ack_seq) || off == offsetof(A9lBlock, ack_result);
}

/* Local copy of the block for the dump: game words from FCRAM, ARM9 words from the private state (not read back). */
static inline void dbgBlockCopy(DbgState *s)
{
    uint32_t b = s->block;
    A9_INVAL(b, (uint32_t)sizeof(A9lBlock));
    for(uint32_t i = 0; i < sizeof(A9lBlock) / 4; i++)
        s->blk[i] = dbgOwnWord(4u * i) ? 0 : A9_LOAD32(b + 4u * i);
    A9lBlock *c = (A9lBlock *)s->blk;
    c->a9_alive = s->aliveCount;
    c->a9_version = s->api->loader_version;
    c->a9_ticks_per_ms = DBG_T2_PER_MS;
    c->a9_idle_us = s->idleUsRep;
    c->a9_action = A9L_ACT_DUMPED;
    c->a9_history_fill = dbgHistFill(s);
    c->heap_bad_index = s->gBadIdx;
    c->heap_bad_value = s->gBadVal;
    if(s->slot < A9L_MAX_MODULES)
    {
        c->module[s->slot].id = A9L_MOD_DEBUG;
        c->module[s->slot].version = DBG_MOD_VERSION;
        c->module[s->slot].alive = s->idleCalls;
        c->module[s->slot].status = dbgModStatus(s);
    }
    c->in_ring.tail = s->inTail;
    c->out_ring.head = s->outHead;
    c->out_ring.dropped = s->outDropped;
    c->ack_seq = s->ackSeq;
    c->ack_result = s->ackResult;
}

/* ---- hang dump (Luma v13.5 exception dump format at FCRAM 0x25000000) ---- */
/* Layout: DbgLumaDumpHdr, 17 register words, [no code, no stack], then the additional data: A9lDumpHdr, A9lBlock copy,
   crash ring, history records. Pure arithmetic; the self-test checks it byte for byte against Luma's struct. */
static inline void dbgDumpLayout(uint32_t crashBytes, uint32_t histBytes, DbgDumpLayout *L)
{
    L->regOff = (uint32_t)sizeof(DbgLumaDumpHdr);
    L->extraOff = L->regOff + 4u * DBG_LUMA_REGS;
    L->blockOff = L->extraOff + (uint32_t)sizeof(A9lDumpHdr);
    L->crashOff = L->blockOff + (uint32_t)sizeof(A9lBlock);
    L->histOff = L->crashOff + crashBytes;
    L->total = L->histOff + histBytes;
    L->crashBytes = crashBytes;
    L->histBytes = histBytes;
}

/* Header + registers (what Luma's detectAndProcessExceptionDumps validates: the two magic words and processor 9 or 11).
   words = DBG_LUMA_REGS + header words buffer: out[0 .. sizeof(DbgLumaDumpHdr)/4 + DBG_LUMA_REGS). */
static inline void dbgDumpHeader(const DbgDumpLayout *L, uint32_t reason, uint32_t r1, uint32_t r2, uint32_t r3, uint32_t *out)
{
    DbgLumaDumpHdr h;
    h.magic[0] = DBG_LUMA_MAGIC0;
    h.magic[1] = DBG_LUMA_MAGIC1;
    h.versionMinor = 3;
    h.versionMajor = 1;
    h.processor = 9;
    h.core = 0;
    h.type = 3;                                    /* indexes Luma's handledExceptionNames: 3 = data abort */
    h.totalSize = L->total;
    h.registerDumpSize = 4u * DBG_LUMA_REGS;
    h.codeDumpSize = 0;
    h.stackDumpSize = 0;
    h.additionalDataSize = L->total - L->extraOff;
    const dbg_u32a *hw = (const dbg_u32a *)&h;
    uint32_t nh = (uint32_t)sizeof(h) / 4;
    for(uint32_t i = 0; i < nh; i++) out[i] = hw[i];
    uint32_t *r = out + nh;
    for(uint32_t i = 0; i < DBG_LUMA_REGS; i++) r[i] = 0;
    r[0] = 0x474E4148u;                            /* "HANG" */
    r[1] = reason;
    r[2] = r1;
    r[3] = r2;
    r[4] = r3;
    r[16] = 0x13;                                  /* CPSR: SVC mode (mode & 0xF = 3: no "incorrect dump" message) */
}

/* Writes the dump and reboots. Returns only if the reboot failed (or the dump cannot be placed). */
static inline int dbgDoDump(DbgState *s, uint32_t reason)
{
    dbgBlockCopy(s);                                             /* local copy first: the dump may overwrite the block */
    const A9lBlock *blk = (const A9lBlock *)s->blk;
    uint32_t cp = blk->crash_phys, cs = blk->crash_size & ~3u;
    if(cs > DBG_DUMP_CRASH_MAX || !dbgInFcram(s, cp, cs)) cs = 0;

    uint32_t start = dbgHistSeek(s, DBG_DUMP_HIST_MAX), hb = 0;
    for(uint32_t pos = start; pos != s->hHead; )
    {
        uint32_t t, sz = dbgHistEntry(s, pos, &t);
        if(sz == 0 || sz > s->hHead - pos) break;
        if(t != A9L_R_PAD) hb += sz;
        pos += sz;
    }

    DbgDumpLayout L;
    dbgDumpLayout(cs, hb, &L);
    if(!dbgInFcram(s, DBG_DUMP_BASE, L.total)) return 0;

    /* 1. crash ring first (memmove: the source may lie in the dump area), 2. history, 3. block, 4. headers last */
    if(cs) dbgFcramMove(s, DBG_DUMP_BASE + L.crashOff, cp, cs);
    uint32_t outAt = DBG_DUMP_BASE + L.histOff;
    for(uint32_t pos = start; pos != s->hHead; )
    {
        uint32_t t, sz = dbgHistEntry(s, pos, &t);
        if(sz == 0 || sz > s->hHead - pos) break;
        if(t != A9L_R_PAD)
        {
            dbgCopyOut(outAt, (const uint32_t *)(const void *)(s->hist + (pos & (DBG_HIST_BYTES - 1u))), sz);
            outAt += sz;
        }
        pos += sz;
    }
    dbgCopyOut(DBG_DUMP_BASE + L.blockOff, s->blk, (uint32_t)sizeof(A9lBlock));
    A9lDumpHdr dk;
    dk.magic[0] = A9L_DUMP_MAGIC0;
    dk.magic[1] = A9L_DUMP_MAGIC1;
    dk.version = 1;
    dk.reason = reason;
    dk.block_bytes = (uint32_t)sizeof(A9lBlock);
    dk.crash_bytes = cs;
    dk.history_bytes = hb;
    dk.pad = 0;
    dbgCopyOut(DBG_DUMP_BASE + L.extraOff, (const uint32_t *)&dk, (uint32_t)sizeof(dk));
    uint32_t hdr[sizeof(DbgLumaDumpHdr) / 4 + DBG_LUMA_REGS];
    dbgDumpHeader(&L, reason, blk->hang_limit_ms, blk->frame, blk->heartbeat[0], hdr);
    dbgCopyOut(DBG_DUMP_BASE, hdr, (uint32_t)sizeof(hdr));
    s->api->flushDCache();
    A9_DRAIN();
    s->dumped = 1;
    A9_REBOOT();
    return 1;
}

/* ---- the two module entries ---- */
static inline void dbgInit(DbgState *s, const CtrdkApi *api)
{
    s->api = api;
    s->fcramLo = api->fcram_lo;
    s->fcramHi = api->fcram_hi;
    s->t16 = (uint16_t)A9_NOW16();
    s->scanNext = s->fcramLo;
    dbgStatsReset(s);
}

/* tick: IRQ context, bounded: clock, block check, alive counter, hang decision. */
static inline void dbgTick(DbgState *s)
{
    dbgTime(s);
    s->tickCalls++;
    if(s->block == 0 || s->dumped) return;
    uint32_t b = s->block;
    if(!dbgBlockMagic(b) || dbgRd(DBG_BF(b, self_phys)) != b || dbgRd(DBG_BF(b, generation)) != s->gen)
    {
        dbgDetach(s);                    /* magic cleared by the exit controller, or a new process: look again */
        return;
    }
    uint32_t flags = dbgRd(DBG_BF(b, flags));
    s->flagsSeen = flags;
    s->aliveCount++;
    if(flags & (A9L_F_HANG_DRY | A9L_F_HANG_DUMP))
    {
        uint32_t hb[A9L_HEARTBEATS];
        A9_INVAL(b + (uint32_t)offsetof(A9lBlock, heartbeat), sizeof(hb));
        for(uint32_t i = 0; i < A9L_HEARTBEATS; i++) hb[i] = A9_LOAD32(b + (uint32_t)offsetof(A9lBlock, heartbeat) + 4u * i);
        int hang = dbgHangEval(&s->hang, s->ms, hb, flags, dbgRd(DBG_BF(b, hang_limit_ms)));
        s->hangSeen = hang;
        if(hang && !(flags & A9L_F_HANG_DRY) && (flags & A9L_F_HANG_DUMP))
        {
            s->dumped = 1;                                   /* the mirror says DUMPED before the dump starts */
            dbgMirror(s);
            s->dumped = 0;
            dbgDoDump(s, A9L_ACT_DUMPED);
        }
    }
    else
    {
        s->hangSeen = 0;
        dbgHangInit(&s->hang, s->ms);
    }
    dbgMirror(s);
}

/* idle: the bulk work, sliced by the budget. */
static inline void dbgIdle(DbgState *s, uint32_t budgetUs)
{
    uint16_t t0 = (uint16_t)A9_NOW16();
    s->idleT0 = t0;
    s->idleBudgetTicks = (uint16_t)((budgetUs * 1072u) >> 10);
    dbgTime(s);
    s->idleCalls++;
    if(s->block == 0)
        dbgScanSlice(s);
    else if(!s->dumped)
    {
        uint32_t flags = dbgRd(DBG_BF(s->block, flags));
        if(flags & (A9L_F_RECORDER | A9L_F_STATS)) dbgDrain(s, flags);
        if(dbgLeft(s)) dbgRequests(s);
        if(dbgLeft(s)) dbgGuard(s, flags);
        if(s->ms - s->idleSecStart >= 1000u)
        {
            s->idleUsRep = dbgUsFromT2(s->idleTicksAcc);
            s->idleTicksAcc = 0;
            s->idleSecStart = s->ms;
        }
    }
    s->idleTicksAcc += (uint16_t)((uint16_t)A9_NOW16() - t0);
}

#endif
