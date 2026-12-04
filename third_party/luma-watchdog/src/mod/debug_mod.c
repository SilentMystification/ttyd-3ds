/* debug.ctrdkmod (GPLv3, part of the ctrdk-loader modification of Luma3DS; MODIFIED VERSION, not the original Luma3DS).
   Freestanding ARM9 module: watchdog, flight recorder, statistics, heap guard scan, hang dump.
   All logic is in ../dbg_logic.h (host self-tested); this file binds it to the ARM946E-S and the real memory map.
   Entries (offsets are read from the ELF symbols by build.sh): mod_init, mod_tick, mod_idle. */
#include <stddef.h>
#include <stdint.h>
#include "ctrdk/arm9link_proto.h"
#include "ctrdk_api.h"

#define A9_LOAD32(a)     (*(volatile uint32_t *)(uintptr_t)(a))
#define A9_STORE32(a, v) (*(volatile uint32_t *)(uintptr_t)(a) = (v))
#define A9_NOW16()       (*(volatile uint16_t *)0x10003008u)       /* timer 2, started by the loader: F/64 */

static inline void a9Cache(uint32_t a, uint32_t n, int clean)
{
    uint32_t p = a & ~31u, e = (a + n + 31u) & ~31u;
    for(; p < e; p += 32)
    {
        if(clean) __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(p) : "memory");   /* clean D line (MVA) */
        else      __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" :: "r"(p) : "memory");    /* invalidate D line (MVA) */
    }
}
#define A9_INVAL(a, n)   a9Cache((a), (n), 0)
#define A9_CLEAN(a, n)   a9Cache((a), (n), 1)
#define A9_DRAIN()       __asm__ volatile("mcr p15, 0, %0, c7, c10, 4" :: "r"(0) : "memory")
#define A9_FLUSH_ALL()   (g_api->flushDCache())
#define A9_REBOOT()      (g_api->mcuReboot())

static const CtrdkApi *g_api;

#include "dbg_logic.h"

static DbgState g;

/* gcc may emit these for struct copies; -fno-tree-loop-distribute-patterns keeps the loops from becoming calls to themselves */
void *memcpy(void *d, const void *s, size_t n)
{
    uint8_t *dd = d;
    const uint8_t *ss = s;
    while(n--) *dd++ = *ss++;
    return d;
}

void *memset(void *d, int c, size_t n)
{
    uint8_t *dd = d;
    while(n--) *dd++ = (uint8_t)c;
    return d;
}

uint32_t mod_init(const CtrdkApi *api)
{
    if(api->version != CTRDK_API_VERSION) return 1;
    g_api = api;
    dbgInit(&g, api);
    return 0;
}

void mod_tick(void) { dbgTick(&g); }

void mod_idle(uint32_t budget_us) { dbgIdle(&g, budget_us); }
