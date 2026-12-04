/* perf.ctrdkmod skeleton (GPLv3, part of the ctrdk-loader modification of Luma3DS; MODIFIED VERSION, not the original
   Luma3DS). It only proves that two modules compose: it finds the control block (same scan rules as debug.ctrdkmod),
   takes its own module slot (id A9L_MOD_PERF) and counts an alive value. No no3d, no core 3, no offload work here. */
#include <stddef.h>
#include <stdint.h>
#include "ctrdk/arm9link_proto.h"
#include "ctrdk_api.h"

#define LD(a)      (*(volatile uint32_t *)(uintptr_t)(a))
#define ST(a, v)   (*(volatile uint32_t *)(uintptr_t)(a) = (v))
#define NOW16()    (*(volatile uint16_t *)0x10003008u)
#define PERF_VERSION 0x00010000u
#define BF(b, f)   ((b) + (uint32_t)offsetof(A9lBlock, f))

static const CtrdkApi *api;
static uint32_t block, gen, slot, alive, scanNext, waitUntilMs, ms, acc, hint;
static uint16_t t16;

static void inval(uint32_t a, uint32_t n)
{
    uint32_t p = a & ~31u, e = (a + n + 31u) & ~31u;
    for(; p < e; p += 32) __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" :: "r"(p) : "memory");
}

static void wr(uint32_t a, uint32_t v)
{
    inval(a, 4);
    ST(a, v);
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(a & ~31u) : "memory");
}

static uint32_t rd(uint32_t a) { inval(a, 4); return LD(a); }

static int valid(uint32_t p)
{
    if((p & (A9L_BLOCK_ALIGN - 1u)) || p < api->fcram_lo || p + sizeof(A9lBlock) > api->fcram_hi) return 0;
    inval(p, 32);
    if(LD(p) != A9L_MAGIC0 || LD(p + 4) != A9L_MAGIC1 || LD(p + 8) != A9L_MAGIC2 || LD(p + 12) != A9L_MAGIC3 ||
       LD(p + 16) != ~A9L_MAGIC0 || LD(p + 20) != ~A9L_MAGIC1 || LD(p + 24) != ~A9L_MAGIC2 || LD(p + 28) != ~A9L_MAGIC3) return 0;
    return (rd(BF(p, version)) >> 16) == A9L_VERSION_MAJOR && rd(BF(p, self_phys)) == p;
}

/* write-only mirror of the private state, rewritten on every idle call (the game may write back a stale line) */
static void mirror(void)
{
    if(slot >= A9L_MAX_MODULES) return;
    uint32_t m = BF(block, module) + 16u * slot;
    wr(m + 4, PERF_VERSION);
    wr(m + 8, alive);
    wr(m + 12, 1);
    wr(m, A9L_MOD_PERF);
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 4" :: "r"(0) : "memory");
}

uint32_t mod_init(const CtrdkApi *a)
{
    if(a->version != CTRDK_API_VERSION) return 1;
    api = a;
    t16 = NOW16();
    scanNext = a->fcram_lo;
    return 0;
}

static void attach(uint32_t p)
{
    block = p;
    hint = 0;
    gen = rd(BF(p, generation));
    slot = A9L_MAX_MODULES;
    for(uint32_t i = 0; i < A9L_MAX_MODULES; i++)
    {
        uint32_t id = rd(BF(p, module) + 16u * i);
        if(id == A9L_MOD_PERF) { slot = i; break; }
        if(id == 0 && slot == A9L_MAX_MODULES) slot = i;
    }
    mirror();
}

void mod_idle(uint32_t budget_us)
{
    uint16_t t0 = NOW16(), lim = (uint16_t)((budget_us * 1072u) >> 10);
    acc += (uint16_t)(t0 - t16);
    t16 = t0;
    while(acc >= CTRDK_T2_KHZ_X1) { acc -= CTRDK_T2_KHZ_X1; ms++; }

    if(block)
    {
        if(!valid(block) || rd(BF(block, generation)) != gen) { hint = block; block = 0; scanNext = api->fcram_lo; return; }
        alive++;
        mirror();
        return;
    }
    if(hint)
    {
        uint32_t h = hint;
        hint = 0;
        if(valid(h)) { attach(h); return; }
    }
    if(ms < waitUntilMs) return;
    while((uint16_t)((uint16_t)NOW16() - t0) < lim)
    {
        for(uint32_t k = 0; k < 16; k++)
        {
            if(scanNext >= api->fcram_hi) { scanNext = api->fcram_lo; waitUntilMs = ms + 1000u; return; }
            uint32_t p = scanNext;
            scanNext += A9L_BLOCK_ALIGN;
            if(rd(p) == A9L_MAGIC0 && valid(p)) { attach(p); return; }
        }
    }
}
