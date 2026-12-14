/* GPU ownership state and the owned clock (gpuown.h; docs/archive/PORT_3DS_EXIT_ROOTCAUSE.md 10). One APT hook feeds it; the
 * live APT status (aptIsActive, a sleep flag) corrects it when the game thread has not run its hooks yet. */
#include "ctrdk/supervisor.h"
#include <3ds.h>

#include "gpuown.h"
#include "plat_internal.h"

static volatile int s_state = GPUOWN_OWNED;
static aptHookCookie s_cookie;
static int s_inited;
static volatile int s_test_away; /* hangtest=home: pretend the HOME Menu has the screen (Debug mode) */

/* Supervisor: the game tells it that the app is suspended (HOME, applet, power menu) or asleep, so its watchdog does
 * not read the missing heartbeat as a hang and reboot (owner rule: HOME and sleep never cause a reset). */
static void supervisor_suspended(int on) {
    (void)on;
    ctrdk_supervisor_set_suspended(on != 0); /* the supervisor watchdog holds its timer while HOME or sleep runs */
    plat_axi_pause(on != 0);                 /* switch axiprobe: a summary at the HOME/sleep change */
    plat_a9hb_pause(on != 0);                /* switch a9hb: HOME/sleep writes 1, the ARM9 watchdog disarms */
    plat_a9l_pause(1, on != 0);             /* the same for the ARM9 hang check (A9L_F_PAUSED) */
}

static void hook(APT_HookType type, void* param) {
    (void)param;
    switch (type) {
    case APTHOOK_ONSUSPEND:
        __atomic_store_n(&s_state, GPUOWN_RELEASED, __ATOMIC_RELEASE);
        supervisor_suspended(1);
        break;
    case APTHOOK_ONSLEEP:
        __atomic_store_n(&s_state, GPUOWN_SLEEPING, __ATOMIC_RELEASE);
        supervisor_suspended(1);
        break;
    case APTHOOK_ONRESTORE:
    case APTHOOK_ONWAKEUP:
        if (__atomic_load_n(&s_state, __ATOMIC_ACQUIRE) != GPUOWN_CLOSED) {
            __atomic_store_n(&s_state, GPUOWN_OWNED, __ATOMIC_RELEASE);
        }
        supervisor_suspended(0);
        break;
    default: break; /* ONEXIT: the exit controller reads the state; nothing to change */
    }
}

void gpuown_init(void) {
    if (s_inited) {
        return;
    }
    s_inited = 1;
    aptHook(&s_cookie, hook, NULL);
}

const char* gpuown_name(GpuOwnState s) {
    switch (s) {
    case GPUOWN_OWNED: return "OWNED";
    case GPUOWN_RELEASED: return "RELEASED";
    case GPUOWN_SLEEPING: return "SLEEPING";
    default: return "CLOSED";
    }
}

GpuOwnState gpuown_state(void) {
    GpuOwnState s = (GpuOwnState)__atomic_load_n(&s_state, __ATOMIC_ACQUIRE);
    if (s == GPUOWN_OWNED && (!aptIsActive() || __atomic_load_n(&s_test_away, __ATOMIC_ACQUIRE))) {
        return GPUOWN_RELEASED; /* the APT event thread has seen the suspend; the game thread's hook has not run yet */
    }
    return s;
}

/* Test only: the same effects as APTHOOK_ONSUSPEND (state RELEASED for every reader, the supervisor and ARM9 pause). */
void gpuown_test_away(int on) {
    (void)gpuown_owned_ms(); /* fold the time up to now with the old state */
    __atomic_store_n(&s_test_away, on != 0, __ATOMIC_RELEASE);
    supervisor_suspended(on);
    (void)gpuown_owned_ms();
}

int gpuown_can_reset(void) { return gpuown_state() == GPUOWN_OWNED && gspHasGpuRight(); }

uint32_t plat_owned_ms(void) { return gpuown_owned_ms(); }

void gpuown_close(void) { __atomic_store_n(&s_state, GPUOWN_CLOSED, __ATOMIC_RELEASE); }

/* The owned clock folds "ticks since the last call while the state was owned" into a counter. A caller that finds the
 * fold busy returns the last value (the clock is polled every 100-250 ms; one skipped fold is made up by the next). */
static volatile int s_fold_busy;
static uint64_t s_last_tick, s_acc_ticks;
static int s_last_owned = 1;

uint32_t gpuown_owned_ms(void) {
    static uint32_t s_ret;
    if (__atomic_exchange_n(&s_fold_busy, 1, __ATOMIC_ACQUIRE)) {
        return s_ret;
    }
    uint64_t now = svcGetSystemTick();
    /* The vblank thread folds the clock at 60 Hz (plat_vblank, gpuown_poll), so two folds are far apart only when this
     * process did not run (HOME Menu, sleep) or the last fold saw "owned" just before it stopped: that gap was not owned
     * time. A gap over 5 s counts as nothing instead of as owned time (a HOME stay of an hour must not look like an hour
     * of a fence wait or a stuck decode thread). */
    if (s_last_tick != 0 && s_last_owned && now - s_last_tick <= 5ull * SYSCLOCK_ARM11) {
        s_acc_ticks += now - s_last_tick;
    }
    s_last_tick = now;
    s_last_owned = gpuown_state() == GPUOWN_OWNED;
    s_ret = (uint32_t)(s_acc_ticks / (SYSCLOCK_ARM11 / 1000u));
    __atomic_store_n(&s_fold_busy, 0, __ATOMIC_RELEASE);
    return s_ret;
}
