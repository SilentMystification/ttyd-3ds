/* Vertical blank thread: the GameCube retrace interrupt on the 3DS. */
#include "plat_internal.h"
#include "ctrdk/crash.h"
#include "gpuown.h"
#include <string.h>

static void (*s_handler)(void);
static Thread s_thread;
static volatile uint32_t s_count;
static volatile int s_run = 1; /* 0 once plat_vblank_stop ran: the thread touches no GSP state after it sees this */
static volatile uint32_t s_waiters; /* threads in plat_vblank_wait_past: the vblank thread signals the arbiter only then */

uint32_t plat_vblank_count(void) { return s_count; }

/* Retrace wake latency (Debug mode): the tick the vblank thread saw the event, against the tick a thread that
 * slept for that retrace got running again. Per window: wakes, sum, max, wakes later than 1 ms. */
static volatile u64 s_vb_tick;
typedef struct { u32 n, late; u64 sum, max; } WakeAcc;
static WakeAcc s_wake_game, s_wake_render;

static void wake_note(WakeAcc* a, u64 now) {
    u64 t = __atomic_load_n(&s_vb_tick, __ATOMIC_ACQUIRE);
    if (t == 0 || now < t) {
        return;
    }
    u64 d = now - t;
    a->n++;
    a->sum += d;
    if (d > a->max) {
        a->max = d;
    }
    if (d > SYSCLOCK_ARM11 / 1000u) {
        a->late++;
    }
}

/* The game thread, right after VIWaitForRetrace's wait slept and returned. */
void plat_vblank_wake_game(uint64_t now) {
    if (plat_debug()) {
        wake_note(&s_wake_game, now);
    }
}

/* The vblank thread, once per window (reads and clears; the writers are racy, for the log only). Times in us. */
void plat_vblank_wake_take(PlatWake* game, PlatWake* render) {
    const u32 us = SYSCLOCK_ARM11 / 1000000u;
    WakeAcc* src[2] = {&s_wake_game, &s_wake_render};
    PlatWake* dst[2] = {game, render};
    for (int i = 0; i < 2; i++) {
        WakeAcc a = *src[i];
        memset(src[i], 0, sizeof(WakeAcc));
        dst[i]->n = a.n;
        dst[i]->late = a.late;
        dst[i]->avg_us = a.n ? (u32)(a.sum / a.n / us) : 0;
        dst[i]->max_us = (u32)(a.max / us);
    }
}

void plat_vblank_wait_past(uint32_t count) {
    if (!__atomic_load_n(&s_run, __ATOMIC_ACQUIRE)) {
        return; /* after plat_vblank_stop (gspExit may follow): gspWaitForVBlank would never return */
    }
    if (s_thread == NULL) {
        gspWaitForVBlank();
        return;
    }
    __atomic_add_fetch(&s_waiters, 1, __ATOMIC_SEQ_CST);
    int slept = 0;
    /* WAIT_IF_LESS_THAN compares signed: s_count wraps after 2^31 vblanks (414 days) */
    while ((s32)(__atomic_load_n(&s_count, __ATOMIC_SEQ_CST) - count) <= 0 && __atomic_load_n(&s_run, __ATOMIC_ACQUIRE)) {
        syncArbitrateAddress((s32*)&s_count, ARBITRATION_WAIT_IF_LESS_THAN, (s32)(count + 1));
        slept = 1;
    }
    if (slept && plat_debug()) {
        wake_note(&s_wake_render, svcGetSystemTick());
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
        __atomic_store_n(&s_vb_tick, nowt, __ATOMIC_RELEASE);
        __atomic_add_fetch(&s_count, 1, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&s_waiters, __ATOMIC_SEQ_CST) != 0) {
            syncArbitrateAddress((s32*)&s_count, ARBITRATION_SIGNAL, -1);
        }
        if (plat_debug() && __atomic_load_n(&s_run, __ATOMIC_ACQUIRE)) {
            plat_gpu_pace_vblank(nowt); /* gspIsPresentPending: GSP shared memory must be mapped */
        }
        crash_wd_alive();
        (void)gpuown_owned_ms(); /* the owned clock folds at 60 Hz, so a HOME stay is never counted as owned time */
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
 * every gspWaitForVBlank and exits (after gspExit that wait does not return: it is a LightEvent_Wait, so the exit
 * does not depend on it). Waiters in plat_vblank_wait_past are woken and return at once. */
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
