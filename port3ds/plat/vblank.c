/* Vertical blank thread: the GameCube retrace interrupt on the 3DS. */
#include "plat_internal.h"
#include "ctrdk/crash.h"

static void (*s_handler)(void);
static Thread s_thread;
static volatile uint32_t s_count;
static volatile uint32_t s_waiters; /* threads in plat_vblank_wait_past: the vblank thread signals the arbiter only then */

uint32_t plat_vblank_count(void) { return s_count; }

void plat_vblank_wait_past(uint32_t count) {
    if (s_thread == NULL) {
        gspWaitForVBlank();
        return;
    }
    __atomic_add_fetch(&s_waiters, 1, __ATOMIC_SEQ_CST);
    /* WAIT_IF_LESS_THAN compares signed: s_count wraps after 2^31 vblanks (414 days) */
    while ((s32)(__atomic_load_n(&s_count, __ATOMIC_SEQ_CST) - count) <= 0) {
        syncArbitrateAddress((s32*)&s_count, ARBITRATION_WAIT_IF_LESS_THAN, (s32)(count + 1));
    }
    __atomic_sub_fetch(&s_waiters, 1, __ATOMIC_SEQ_CST);
}

void plat_gpu_pace_vblank(u64 now); /* plat/gpu.c: the pacing counters (Debug mode) */

static void vblank_thread(void* arg) {
    (void)arg;
    plat_crash_install_thread();
    plat_thread_register("vblank", 16 * 1024);
    u64 last = svcGetSystemTick();
    for (;;) {
        gspWaitForVBlank();
        u64 nowt = svcGetSystemTick();
        if (nowt - last > 500ull * (SYSCLOCK_ARM11 / 1000u)) {
            PLOG_W("vblank: gap %lu ms before tick %lu (suspended, or the interrupt was missed)",
                   (unsigned long)((nowt - last) / (SYSCLOCK_ARM11 / 1000u)), (unsigned long)(s_count + 1));
        }
        last = nowt;
        __atomic_add_fetch(&s_count, 1, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&s_waiters, __ATOMIC_SEQ_CST) != 0) {
            syncArbitrateAddress((s32*)&s_count, ARBITRATION_SIGNAL, -1);
        }
        if (plat_debug()) {
            plat_gpu_pace_vblank(nowt);
        }
        crash_wd_alive();
        /* HOME is seen here up to a game frame before the game thread's aptMainLoop reacts. */
        if (aptShouldJumpToHome()) {
            plat_cpu_limit_home_pressed();
        }
        if (s_handler != NULL) {
            s_handler();
        }
    }
}

void plat_vblank_start(void (*handler)(void)) {
    s_handler = handler;
    if (s_thread != NULL) {
        return;
    }
    /* High priority: retrace handling is short and the game thread waits on it. */
    s_thread = threadCreate(vblank_thread, NULL, 16 * 1024, 0x20, 1, false);
    if (s_thread == NULL) {
        s_thread = threadCreate(vblank_thread, NULL, 16 * 1024, 0x20, 0, false);
    }
    if (s_thread == NULL) {
        plat_fatal("vblank: no thread");
    }
}
