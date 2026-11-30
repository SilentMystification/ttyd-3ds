/* Vertical blank thread: the GameCube retrace interrupt on the 3DS. */
#include "plat_internal.h"
#include "ctrdk/crash.h"

static void (*s_handler)(void);
static Thread s_thread;
static volatile uint32_t s_count;
static volatile int s_run = 1; /* 0 once plat_vblank_stop ran: the thread touches no GSP state after it sees this */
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
    while (__atomic_load_n(&s_run, __ATOMIC_ACQUIRE)) {
        gspWaitForVBlank();
        if (!__atomic_load_n(&s_run, __ATOMIC_ACQUIRE)) {
            break; /* stopped while waiting: GSP may be closed by now, so no further GSP call */
        }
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
        if (plat_debug() && __atomic_load_n(&s_run, __ATOMIC_ACQUIRE)) {
            plat_gpu_pace_vblank(nowt); /* gspIsPresentPending: GSP shared memory must be mapped */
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

/* Before any gspExit/gfxExit (plat_quit, message_screen): the thread must not touch GSP after that (the exit-to-HOME
 * crash: gspIsPresentPending on unmapped shared memory). The flag is cleared first; then the thread is joined for at
 * most 500 ms (it leaves at the next vblank). When the join times out the thread is left; it checks the flag after
 * every gspWaitForVBlank (which returns with an error once GSP is closed) and exits. Waiters in
 * plat_vblank_wait_past are woken and fall back to gspWaitForVBlank. */
void plat_vblank_stop(void) {
    if (!__atomic_exchange_n(&s_run, 0, __ATOMIC_ACQ_REL) || s_thread == NULL) {
        return;
    }
    Thread t = s_thread;
    __atomic_add_fetch(&s_count, 1, __ATOMIC_SEQ_CST);
    syncArbitrateAddress((s32*)&s_count, ARBITRATION_SIGNAL, -1);
    if (threadJoin(t, 500000000ULL) == 0) {
        threadFree(t);
        s_thread = NULL;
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
