/* ctrdk-loader (GPLv3). Part of the modified Luma3DS build in third_party/luma-watchdog: MODIFIED VERSION, NOT the
   original Luma3DS; do not report problems with it to the Luma3DS authors. See LICENSE-GPLv3.

   Shared constants of the loader and the ARM9 modules: slot table, loader API, ITCM module table.
   Pure C99 + stdint: the Luma build, the module builds and the host self-test include this same file. */
#ifndef CTRDK_API_H
#define CTRDK_API_H

#include <stdint.h>

#ifdef CTRDK_USE_CFG_H          /* build.sh writes ctrdk_cfg.h: A0_VERIFIED and optional slot overrides */
#include "ctrdk_cfg.h"
#endif

#define CTRDK_LOADER_VERSION   0x00010000u   /* (major << 16) | minor; reported in A9lBlock.a9_version */
#define CTRDK_API_VERSION      1u

/* ---- fixed ARM9 RAM slot table ------------------------------------------------------------------------------
   One slot per module id. A module is linked to run at its slot base (header.load_addr must equal it). The slots
   must lie in ARM9 RAM that Kernel9 and Process9 do not use. UNVERIFIED: until the A0 survey data exists these
   are conservative guesses at the top of the N3DS window 0x08000000-0x0817FFFF (the topmost 320 KB). The loader
   additionally checks every slot against the "candidate free" ranges it computes from the FIRM it boots (the A0
   logic), and refuses "on" mode unless the build defines A0_VERIFIED. Change the numbers (or pass
   -DCTRDK_SLOT_DEBUG_BASE=... to build.sh through CTRDK_CFLAGS) only from A0 log data. */
#ifndef CTRDK_SLOT_DEBUG_BASE
#define CTRDK_SLOT_DEBUG_BASE  0x08140000u
#endif
#ifndef CTRDK_SLOT_DEBUG_SIZE
#define CTRDK_SLOT_DEBUG_SIZE  0x00030000u
#endif
/* The perf slot is in the free ITCM slice (docs/archive/ARM9_A0_RESULTS_20261205.md section 7). ITCM map of the payload build:
     0x01FF8000 .. __itcm_end__ (0x01FF97E0 in the build before this change)   payload code, data, bss
     0x01FF9E00 .. 0x01FFA500   perf slot (1792 bytes; perf needs 1632: code 1572 + bss 60; moved up from 0x01FF9A00 by patch 0009, the heartbeat watchdog code grew the payload image to 0x01FF9D40)
     0x01FFA500 .. 0x01FFA700   free (512 bytes)
     0x01FFA700 .. 0x01FFA800   live CP15 / PXI snapshot of the IRQ hook (WD_LIVE_ADDR, 256 bytes)
     0x01FFA800 .. 0x01FFB800   payload ITCM stack
   Kernel9 region 1 covers 0x01FF8000-0x01FFFFFF (32 KB) (3dbrew Memory_layout, quoted in the A0 results section 5.2), and the
   payload hook code already runs there. build.sh checks that __itcm_end__ stays at or below the perf slot base. */
#ifndef CTRDK_SLOT_PERF_BASE
#define CTRDK_SLOT_PERF_BASE   0x01FF9E00u
#endif
#ifndef CTRDK_SLOT_PERF_SIZE
#define CTRDK_SLOT_PERF_SIZE   0x00000700u
#endif
#define CTRDK_ITCM_BASE        0x01FF8000u
#define WD_LIVE_ADDR           0x01FFA700u   /* snapshot of the live CP15 and PXI state, written by the IRQ hook (256 bytes) */
#define WD_LIVE_BYTES          0x100u
#define CTRDK_IS_ITCM(a)       ((a) >= CTRDK_ITCM_BASE && (a) < WD_LIVE_ADDR)

#define CTRDK_ITCM_GRANT_BYTES 0u            /* a module asks for no extra ITCM; the perf slot is its RAM request itself */

#ifdef A0_VERIFIED
#define CTRDK_A0_VERIFIED 1
#else
#define CTRDK_A0_VERIFIED 0
#endif

#define CTRDK_MAX_MODS         4u            /* = A9L_MAX_MODULES */

/* Hook timing. Timer 3 (existing probe timer) is the tick source, timer 2 the free running clock. */
#define CTRDK_T2_KHZ_X1        1047u         /* ARM9 timer 2 at F/64 = 67.027964 MHz / 64 = 1047.31 kHz: ticks per ms */
#define CTRDK_TICK_PERIOD_MS   10u           /* timer 3 IRQ period (655 ticks of F/1024) */
#define CTRDK_DEFAULT_TICK_US  20u           /* default tick() budget */
#define CTRDK_DEFAULT_IDLE_US  100u          /* default idle() budget */
#define CTRDK_MAX_TICK_US      200u          /* a header may not request more (an IRQ-context call) */
#define CTRDK_MAX_IDLE_US      1000u
#define CTRDK_OVERRUN_LIMIT    16u           /* consecutive budget overruns before a module is switched off */
#define CTRDK_IDLE_DUTY_SHIFT  2u            /* idle() runs at most once per (budget << 2): 25 % duty */

/* ---- what a module gets from the loader -------------------------------------------------------------------- */
struct CtrdkItcmTab;
typedef struct CtrdkApi {
    uint32_t version;                         /* CTRDK_API_VERSION */
    uint32_t loader_version;                  /* CTRDK_LOADER_VERSION */
    uint32_t fcram_lo, fcram_hi;              /* ARM9 view of FCRAM: 0x20000000 .. 0x28000000 (O3DS) / 0x30000000 (N3DS) */
    uint32_t t2_ticks_per_ms;                 /* rate of the free running timer 2 (value register 0x10003008, 16 bit) */
    uint32_t flags;                           /* bit0: built with A0_VERIFIED */
    uint32_t (*mcuReboot)(void);              /* MCU reg 0x20 bit 2 (restricted I2C). Returns only if it failed (0 = no). */
    void (*flushDCache)(void);                /* clean the whole D-cache and drain the write buffer */
    const struct CtrdkItcmTab *tab;           /* the dispatcher's table (budget overrun counters); read only; may be 0 in tests */
} CtrdkApi;

/* Module entry points (ARM state, called from ITCM code with blx):
     uint32_t mod_init(const CtrdkApi *api);   once, from the first timer tick. 0 = ok. bss is already zero.
     void     mod_tick(void);                  every CTRDK_TICK_PERIOD_MS, IRQ context, IRQs masked, budget header.tick_budget_us
     void     mod_idle(uint32_t budget_us);    from the Kernel9 idle loop before its WFI, budget header.idle_budget_us
   Stack: at most 512 bytes per call. No libc, no static constructors.
   mod_idle runs with IRQs masked (the dispatcher masks them, so tick and idle never interleave): the IRQ latency the
   idle work causes is at most its budget. */

/* ---- ITCM module table (written at patch time, read by the dispatchers) ------------------------------------- */
enum { CTRDK_ST_OFF = 0, CTRDK_ST_PENDING = 1, CTRDK_ST_RUNNING = 2, CTRDK_ST_FAILED = 3 };

typedef struct CtrdkItcmMod {
    uint32_t id;
    uint32_t entryInit, entryTick, entryIdle; /* absolute addresses, 0 = none */
    uint16_t tickTicks, idleTicks;            /* budgets in timer 2 ticks */
    uint16_t idleGap;                         /* min timer 2 ticks between idle() starts */
    uint16_t lastIdle;                        /* timer 2 value at the last idle() start */
    uint8_t  dead, skipTick, skipIdle, consec;
    uint16_t idleBudgetUs;
    uint16_t worstTick, worstIdle;            /* timer 2 ticks */
    uint32_t tickOverruns, idleOverruns;
    uint32_t tickCalls, idleCalls;
} CtrdkItcmMod;

typedef struct CtrdkItcmTab {
    uint32_t state;                           /* CTRDK_ST_* */
    uint32_t n;                               /* modules in m[] */
    uint32_t failReason;                      /* 1 timer 2 busy, 2 module init failed */
    CtrdkApi api;
    CtrdkItcmMod m[CTRDK_MAX_MODS];
} CtrdkItcmTab;

#endif
