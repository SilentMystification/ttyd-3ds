/* Linear-heap statistics (Debug mode only; non-retail builds). The linker sends every call of linearAlloc,
 * linearMemAlign and linearFree (the game's, citro3d's and libctru's callers) here (--wrap=..., CMakeLists.txt).
 * Each live block is kept in a bounded hash table (pointer, size, call site = return address, which tools
 * addr2line); plat_linstat_log() (game/vi.c, every 60 game frames) writes the free linear memory, the largest
 * free block (a bounded bisection with real allocations freed at once) and the five call sites holding most bytes. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <3ds.h>

#include "plat/plat.h"

void* __real_linearAlloc(size_t);
void* __real_linearMemAlign(size_t, size_t);
void __real_linearFree(void*);

/* libctru's linear heap (2.7.0, allocator/linear.cpp) takes no lock. The GX words side (gxsplit=1: the gxback thread),
 * the game thread, the render thread and the job workers all allocate or free in it: every call goes through this one
 * lock (every build; --wrap=linearAlloc,linearMemAlign,linearFree in CMakeLists.txt). Re-entry on the same thread (a
 * wrapped call inside another) takes it once. An uncontended LightLock is no system call. */
static LightLock s_lin_lock = 1;
static __thread int t_lin;
static inline void lin_lock(void) {
    if (t_lin++ == 0) {
        LightLock_Lock(&s_lin_lock);
    }
}
static inline void lin_unlock(void) {
    if (--t_lin == 0) {
        LightLock_Unlock(&s_lin_lock);
    }
}

#ifndef TTYD_RETAIL
void plat_gpu_arena_log(void); /* gpu.c */

#define LS_BLOCKS 8192 /* live blocks tracked (power of 2) */
#define LS_SITES 96    /* distinct call sites tracked */

typedef struct {
    void* p;
    uint32_t size;
    uint32_t site; /* index into s_site + 1; 0 = empty, ~0 = deleted */
} LsBlock;
typedef struct {
    uint32_t pc;
    uint32_t bytes; /* live */
    uint32_t count; /* live blocks */
    uint32_t total; /* ever allocated, bytes */
} LsSite;

static LsBlock s_blk[LS_BLOCKS];
static LsSite s_site[LS_SITES];
static uint32_t s_nsite, s_lost_blocks, s_lost_bytes;
static volatile int s_lock;
static __thread int t_in;

static void ls_lock(void) {
    while (__atomic_exchange_n(&s_lock, 1, __ATOMIC_ACQUIRE)) {
    }
}
static void ls_unlock(void) { __atomic_store_n(&s_lock, 0, __ATOMIC_RELEASE); }

static void ls_add(void* p, uint32_t pc) {
    if (p == NULL) {
        return;
    }
    uint32_t size = (uint32_t)linearGetSize(p);
    ls_lock();
    uint32_t si = 0;
    for (; si < s_nsite; si++) {
        if (s_site[si].pc == pc) {
            break;
        }
    }
    if (si == s_nsite) {
        if (s_nsite < LS_SITES) {
            s_site[s_nsite++].pc = pc;
        } else {
            si = LS_SITES - 1; /* overflow: shared with the last site */
        }
    }
    uint32_t h = ((uint32_t)(uintptr_t)p >> 6) & (LS_BLOCKS - 1), n = 0;
    while (s_blk[h].site != 0 && s_blk[h].site != ~0u && n < LS_BLOCKS) {
        h = (h + 1) & (LS_BLOCKS - 1);
        n++;
    }
    if (n == LS_BLOCKS) {
        s_lost_blocks++;
        s_lost_bytes += size;
    } else {
        s_blk[h].p = p;
        s_blk[h].size = size;
        s_blk[h].site = si + 1;
        s_site[si].bytes += size;
        s_site[si].count++;
    }
    s_site[si].total += size;
    ls_unlock();
}

static void ls_del(void* p) {
    if (p == NULL) {
        return;
    }
    ls_lock();
    uint32_t h = ((uint32_t)(uintptr_t)p >> 6) & (LS_BLOCKS - 1);
    for (uint32_t n = 0; n < LS_BLOCKS && s_blk[h].site != 0; n++) {
        if (s_blk[h].site != ~0u && s_blk[h].p == p) {
            LsSite* s = &s_site[s_blk[h].site - 1];
            s->bytes -= s_blk[h].size;
            s->count--;
            s_blk[h].site = ~0u;
            break;
        }
        h = (h + 1) & (LS_BLOCKS - 1);
    }
    ls_unlock();
}

void* __wrap_linearAlloc(size_t size) {
    lin_lock();
    void* p = __real_linearAlloc(size);
    lin_unlock();
    if (!t_in) {
        ls_add(p, (uint32_t)(uintptr_t)__builtin_return_address(0));
    }
    return p;
}
void* __wrap_linearMemAlign(size_t size, size_t align) {
    t_in++; /* linearAlloc may call linearMemAlign: the outer call is the site */
    lin_lock();
    void* p = __real_linearMemAlign(size, align);
    lin_unlock();
    t_in--;
    if (!t_in) {
        ls_add(p, (uint32_t)(uintptr_t)__builtin_return_address(0));
    }
    return p;
}
void __wrap_linearFree(void* p) {
    ls_del(p);
    lin_lock();
    __real_linearFree(p);
    lin_unlock();
}

/* Largest block: bisection on real allocations (4 KiB steps), each freed at once. */
static uint32_t ls_largest(uint32_t free_bytes) {
    uint32_t lo = 0, hi = free_bytes >> 12; /* pages */
    t_in++;
    while (lo < hi) {
        uint32_t mid = (lo + hi + 1) >> 1;
        lin_lock();
        void* p = __real_linearMemAlign((size_t)mid << 12, 0x1000);
        if (p != NULL) {
            __real_linearFree(p);
        }
        lin_unlock();
        if (p != NULL) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    t_in--;
    return lo << 12;
}

void plat_linstat_log(uint32_t frame) {
    uint32_t free_b = linearSpaceFree();
    uint32_t big = ls_largest(free_b);
    uint32_t top[5] = {0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu};
    uint32_t live = 0, nlive = 0;
    ls_lock();
    for (uint32_t i = 0; i < s_nsite; i++) {
        live += s_site[i].bytes;
        nlive += s_site[i].count;
    }
    for (int k = 0; k < 5; k++) {
        uint32_t best = 0xffffffffu, bb = 0;
        for (uint32_t i = 0; i < s_nsite; i++) {
            int used = 0;
            for (int j = 0; j < k; j++) {
                used |= top[j] == i;
            }
            if (!used && s_site[i].bytes >= bb && s_site[i].bytes > 0) {
                bb = s_site[i].bytes;
                best = i;
            }
        }
        top[k] = best;
    }
    char line[400];
    int n = snprintf(line, sizeof(line), "linstat f%u: free %lu KiB largest %lu KiB tracked %lu KiB in %lu blocks (lost %lu/%lu KiB) top:",
                     (unsigned)frame, (unsigned long)(free_b >> 10), (unsigned long)(big >> 10), (unsigned long)(live >> 10),
                     (unsigned long)nlive, (unsigned long)s_lost_blocks, (unsigned long)(s_lost_bytes >> 10));
    for (int k = 0; k < 5 && top[k] != 0xffffffffu && n < (int)sizeof(line) - 60; k++) {
        n += snprintf(line + n, sizeof(line) - n, " %08lx=%luK/%lu", (unsigned long)s_site[top[k]].pc,
                      (unsigned long)(s_site[top[k]].bytes >> 10), (unsigned long)s_site[top[k]].count);
    }
    ls_unlock();
    PLOG_I("%s", line);
    plat_gpu_arena_log();
}
#else
/* retail: the lock only (no statistics) */
void* __wrap_linearAlloc(size_t size) {
    lin_lock();
    void* p = __real_linearAlloc(size);
    lin_unlock();
    return p;
}
void* __wrap_linearMemAlign(size_t size, size_t align) {
    lin_lock();
    void* p = __real_linearMemAlign(size, align);
    lin_unlock();
    return p;
}
void __wrap_linearFree(void* p) {
    lin_lock();
    __real_linearFree(p);
    lin_unlock();
}
#endif

/* Largest free linear block for the crash report's memory line (CrashAppInfo.linear_largest): the same bisection,
 * 4 KiB steps, at most 14 allocations freed at once. It calls the unwrapped functions, so the crashing thread never
 * waits for the heap lock or the tracking lock. */
unsigned plat_linstat_largest(void) {
#define LS_ALLOC __real_linearMemAlign
#define LS_FREE __real_linearFree
    uint32_t lo = 0, hi = linearSpaceFree() >> 12;
    while (lo < hi) {
        uint32_t mid = (lo + hi + 1) >> 1;
        void* p = LS_ALLOC((size_t)mid << 12, 0x1000);
        if (p != NULL) {
            LS_FREE(p);
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    return lo << 12;
}
