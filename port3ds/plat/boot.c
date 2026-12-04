/* Process entry for the TTYD 3DS port.
 *
 * Order matters:
 *   1. New 3DS check (the port is N3DS only), clock and L2 for a 3dsx (a CIA
 *      gets them from its ExHeader).
 *   2. Working directory sdmc:/3ds/ttyd, debug switches, log (direct writes
 *      until the writer thread runs), exception handler.
 *   3. Core 1 time limit and the APT hook, memory placement (QTM), log
 *      writer and watchdog on core 1.
 *   4. The game: ttyd_main() is the decomp's main(), which never returns.
 *      The frame loop calls plat_frame_poll(); when the system asks the app
 *      to close, plat_shutdown() ends the process cleanly.
 */
#include <errno.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <netinet/in.h>
#include <3ds/3dslink.h>

#include "plat_internal.h"
#include "ctrdk/crash.h"
#include "ctrdk/supervisor.h"

extern u32 __ctru_heap_size, __ctru_linear_heap_size;
#include "port3ds_build.h"

#define DATA_DIR "sdmc:/3ds/ttyd"

/* The decomp's main(), renamed for the port (port3ds/CMakeLists.txt). */
extern int ttyd_main(void);

/* Main thread stack for a 3dsx (a CIA takes StackSize from the ExHeader). */
u32 __stacksize__ = 0x40000;

static int s_new3ds;
static int s_netload;
static u64 s_boot_tick;
static u32 s_cpu_limit = 80;
static u32 s_cpu_limit_orig = 30; /* the limit before this process set its own */
static int s_cpu_restored;
static volatile int s_cpu_home_early; /* HOME press already lowered the limit (set before the suspend hook) */
static aptHookCookie s_apt_cookie;

void plat_cpu_limit_restore(void); /* below */

uint64_t plat_ticks(void) { return svcGetSystemTick(); }
uint64_t plat_boot_tick(void) { return s_boot_tick; }
uint32_t plat_uptime_ms(void) { return (uint32_t)((svcGetSystemTick() - s_boot_tick) / (PLAT_TICKS_PER_SEC / 1000u)); }
int plat_is_new3ds(void) { return s_new3ds; }

/* Heap and linear memory in use, for the requirements checked at boot. */
void plat_memory_log(const char* when) {
    /* mallinfo walks every free chunk of the heap and linearSpaceFree every block of the linear heap: the time
     * is in the line, because the game thread calls this every 1800 frames (vi.c) */
    u64 t0 = svcGetSystemTick();
    struct mallinfo mi = mallinfo();
    u32 lin_free = linearSpaceFree();
    u32 us = (u32)((svcGetSystemTick() - t0) / (PLAT_TICKS_PER_SEC / 1000000u));
    PLOG_I("memory %s: heap %lu KiB in use of %lu (arena %lu), linear %lu KiB free of %lu (measured in %lu us)", when,
           (unsigned long)(mi.uordblks >> 10), (unsigned long)(__ctru_heap_size >> 10), (unsigned long)(mi.arena >> 10),
           (unsigned long)(lin_free >> 10), (unsigned long)(__ctru_linear_heap_size >> 10), (unsigned long)us);
}
/* Switch bgreport=N (vi.c): what this launch has running, in every mode (plat_log_always), to compare Debug mode
 * off and on. threads: the kernel's list for this process (-1 when the call fails); created: threads made through
 * threadCreate since boot (plat/sdio.c wrap; exited ones count); the heap figures are mallinfo's (a heap walk:
 * once, on request); process: svcGetProcessInfo type 0 (heap, code, data and linear pages of the process). */
int plat_sd_threads_created(void); /* plat/sdio.c */
void plat_bg_report(void) {
    s32 n = -1;
    u32 ids[64];
    if (R_FAILED(svcGetThreadList(&n, ids, 64, CUR_PROCESS_HANDLE))) {
        n = -1;
    }
    s64 used = -1;
    if (R_FAILED(svcGetProcessInfo(&used, CUR_PROCESS_HANDLE, 0))) {
        used = -1;
    }
    struct mallinfo mi = mallinfo();
    plat_log_always("bgreport: debug %d threads %ld created %d heap in use %lu KiB arena %lu KiB linear free %lu KiB "
                    "process %lld KiB",
                    plat_debug(), (long)n, plat_sd_threads_created(), (unsigned long)(mi.uordblks >> 10),
                    (unsigned long)(mi.arena >> 10), (unsigned long)(linearSpaceFree() >> 10),
                    used < 0 ? -1LL : (long long)(used >> 10));
}

/* The heap's extent without a walk: newlib's malloc takes all of its memory with sbrk and gives the top back
 * once more than the trim threshold (128 KiB) is free there, so the arena (`sbrked_mem`, the mallinfo arena)
 * is the memory in use plus free holes plus at most 128 KiB, and newlib keeps its high-water mark
 * (`max_sbrked_mem`, raised in malloc_extend_top; a statistic only). heap size - peak arena is the least room
 * an allocation had at any moment (holes not counted: a lower bound of the free margin). */
extern struct mallinfo __malloc_current_mallinfo;
extern unsigned long __malloc_max_sbrked_mem;
void __malloc_lock(struct _reent*);
void __malloc_unlock(struct _reent*);

uint32_t plat_heap_size(void) { return __ctru_heap_size; }
uint32_t plat_heap_arena(void) { return (uint32_t)__atomic_load_n(&__malloc_current_mallinfo.arena, __ATOMIC_RELAXED); }

/* The peak arena since the last call, then starts a new period at the arena now. */
uint32_t plat_heap_peak_take(void) {
    __malloc_lock(_REENT);
    uint32_t peak = (uint32_t)__malloc_max_sbrked_mem;
    __malloc_max_sbrked_mem = __malloc_current_mallinfo.arena;
    __malloc_unlock(_REENT);
    return peak;
}

/* One log line per large port-side allocation (the GX tables, conversion buffers), with the arena after it. */
void plat_heap_note(const char* what, unsigned long bytes) {
    PLOG_I("heap: %s %lu KiB (arena %lu KiB of %lu)", what, bytes >> 10, (unsigned long)(plat_heap_arena() >> 10),
           (unsigned long)(__ctru_heap_size >> 10));
}

uint64_t plat_rtc_ms_since_1900(void) { return osGetTime(); }
int plat_started_by_netload(void) { return s_netload; }
const char* plat_build_string(void) { return PORT3DS_BUILD_STRING; }
/* A development build is one whose PORT3DS_VERSION has "-dev" (cmake/BuildStamp.cmake). */
int plat_is_dev_build(void) {
    static int s_dev = -1; /* the string test once, not per frame */
    if (s_dev < 0) {
        s_dev = strstr(PORT3DS_VERSION, "-dev") != NULL;
    }
    return s_dev;
}

/* The ctr-devkit supervisor link (boot ensure, the heartbeat thread) is OPT-IN (incident 2026-12-03, docs/CTR_DEVKIT_PLAN.md
 * "Supervisor: boot safety"): it needs all of: the switch "supervisor" (or "svon"), Debug mode (the update server's
 * rule, see plat_devupdate_enabled), and no kill switch (sdmc:/3ds/ttyd/nosupervisor or sdmc:/3ds/ctrdk/nosupervisor).
 * Default: nothing. No ensure, no heartbeat thread, no pm:app, AM or srv lookup for the supervisor.
 * Decided once: a heartbeat that stops would look like a hang to the supervisor. */
#define SV_START_FRAME 180 /* game frames (about 3 s) before the one supervisor start */
static int supervisor_wanted(void) {
    static int s_on = -1;
    if (s_on < 0) {
        s_on = (plat_switch_has("supervisor") || plat_switch_has("svon")) && plat_devupdate_enabled();
        /* The owner's kill switches (any file manager can make them): no ensure, no heartbeat thread, so
         * nothing in this app starts the supervisor. */
        if (s_on && (access(DATA_DIR "/nosupervisor", F_OK) == 0 || access("sdmc:/3ds/ctrdk/nosupervisor", F_OK) == 0)) {
            s_on = 0;
            PLOG_W("boot: supervisor: off (kill switch nosupervisor in %s or sdmc:/3ds/ctrdk)", DATA_DIR);
        }
    }
    return s_on;
}

int plat_supervisor_link(void) { return supervisor_wanted(); }

/* The ensure thread's end (libs/ctr-devkit/supervisor/client.c): runs on that thread. */
static void sv_ensure_done(int32_t result, uint32_t ms, void* user) {
    PLOG_I("supervisor: ensure (started at game frame %u): %08lx in %lu ms", (unsigned)(uintptr_t)user,
           (unsigned long)result, (unsigned long)ms);
}

static void cpu_limit_set(u32 value, const char* why) {
    Result r = APT_SetAppCpuTimeLimit(value);
    PLOG_I("cpu limit: %lu%% (%s) result %08lx", (unsigned long)value, why, (unsigned long)r);
}

/* Called from the vblank thread (60 Hz, independent of the game's frame rate)
 * the first time aptShouldJumpToHome() is true, i.e. as soon as libctru's APT
 * event thread has seen the HOME signal. The suspend hook below only runs
 * inside aptMainLoop on the game thread, once per game frame, so this gets
 * core 1 back to the HOME Menu sooner. Idempotent; the restore hook clears it.
 * Makes an IPC call and takes no lock the game thread can hold. */
void plat_cpu_limit_home_pressed(void) {
    if (s_cpu_home_early) {
        return;
    }
    s_cpu_home_early = 1;
    char why[48];
    snprintf(why, sizeof why, "HOME pressed, early, vblank %lu", (unsigned long)plat_vblank_count());
    cpu_limit_set(30, why);
}

/* Runs in the thread that calls aptMainLoop (the game thread). The HOME Menu
 * and sleep get core 1 back; closing them restores the game's value. */
static void apt_hook(APT_HookType type, void* param) {
    (void)param;
    switch (type) {
    case APTHOOK_ONSUSPEND:
        if (s_cpu_home_early) {
            PLOG_I("cpu limit: HOME menu opens (30%% already set early)");
        } else {
            cpu_limit_set(30, "HOME menu opens");
        }
        break;
    case APTHOOK_ONSLEEP: cpu_limit_set(30, "sleep"); break;
    case APTHOOK_ONRESTORE:
        s_cpu_home_early = 0;
        cpu_limit_set(s_cpu_limit, "HOME menu closed");
        break;
    case APTHOOK_ONWAKEUP: cpu_limit_set(s_cpu_limit, "wake"); break;
    case APTHOOK_ONEXIT: plat_cpu_limit_restore(); break;
    default: break;
    }
}

/* Puts back the limit the process had before plat_cpu_limit_init. The
 * Homebrew Launcher runs in this process after a title takeover, so a limit
 * left at 80 would starve its netloader of core 1. */
void plat_cpu_limit_restore(void) {
    if (s_cpu_restored) {
        return;
    }
    s_cpu_restored = 1;
    if (s_cpu_limit_orig == 0) {
        /* Setting 0 is refused (e0e01bf4); the process started with it, so
         * there is nothing to put back. */
        PLOG_I("cpu limit: original 0%%, nothing to restore");
        return;
    }
    Result r = APT_SetAppCpuTimeLimit(s_cpu_limit_orig);
    PLOG_I("cpu limit: restored to %lu%% result %08lx", (unsigned long)s_cpu_limit_orig, (unsigned long)r);
}

void plat_cpu_limit_init(void) {
    u32 orig = 0;
    if (R_SUCCEEDED(APT_GetAppCpuTimeLimit(&orig))) {
        s_cpu_limit_orig = orig;
    } else {
        s_cpu_limit_orig = 30;
    }
    PLOG_I("cpu limit: before this process %lu%%", (unsigned long)s_cpu_limit_orig);
    /* The process maximum for core 1 comes from the ExHeader (MaxCpu); a
     * limit above it is refused and core 1 stays at 0. */
    s64 max = 0;
    Handle rl = 0;
    Result rr = svcGetResourceLimit(&rl, CUR_PROCESS_HANDLE);
    if (R_SUCCEEDED(rr)) {
        ResourceLimitType cat = RESLIMIT_CPUTIME;
        s64 values[1] = {0};
        rr = svcGetResourceLimitLimitValues(values, rl, &cat, 1);
        if (R_SUCCEEDED(rr)) {
            max = values[0];
        }
        svcCloseHandle(rl);
    }
    PLOG_I("cpu limit: process maximum %lld%% result %08lx", (long long)max, (unsigned long)rr);

    s_cpu_limit = (u32)plat_switch_int("cpulimit", 80);
    if (s_cpu_limit < 5 || s_cpu_limit > 80) {
        s_cpu_limit = 80;
    }
    if (max > 0 && (s64)s_cpu_limit > max) {
        s_cpu_limit = (u32)max;
    }
    Result sr = APT_SetAppCpuTimeLimit(s_cpu_limit);
    u32 now = 0;
    APT_GetAppCpuTimeLimit(&now);
    PLOG_I("cpu limit: core 1 set %lu%% result %08lx, now %lu%%", (unsigned long)s_cpu_limit, (unsigned long)sr,
           (unsigned long)now);
    aptHook(&s_apt_cookie, apt_hook, NULL);
}

/* devupdate (plat/devupdate.c): during a transfer the network gets more of core 1. */
void plat_cpu_limit_transfer(int on) {
    cpu_limit_set(on ? 30 : s_cpu_limit, on ? "devupdate transfer" : "devupdate transfer done");
}

int plat_frame_poll(void) {
    static int s_boot_marked;
    if (!s_boot_marked) {
        s_boot_marked = 1;
        plat_sd_boot_done(); /* the game loop has begun: SD calls on cores 0 and 2 count as regressions */
    }
    /* A long gap between two polls: the process was suspended (Rosalina menu) or the game stalled. */
    static u64 s_last_poll;
    u64 nowt = svcGetSystemTick();
    if (s_last_poll != 0 && nowt - s_last_poll > 1500ull * (SYSCLOCK_ARM11 / 1000u)) {
        PLOG_W("frame: gap %lu ms since the last frame poll (suspend? vblank %lu)",
               (unsigned long)((nowt - s_last_poll) / (SYSCLOCK_ARM11 / 1000u)), (unsigned long)plat_vblank_count());
    }
    s_last_poll = nowt;
    plat_wd_progress();
    if (supervisor_wanted()) {
        /* ctr-devkit supervisor (docs/CTR_DEVKIT_PLAN.md "Supervisor"): stores two words; a client
         * thread sends them once per second. A held watchdog (load, menu) is reported as loading. */
        static u32 s_sv_frame;
        ctrdk_supervisor_heartbeat(++s_sv_frame, crash_wd_held() ? CTRDK_SV_HB_LOADING : 0);
        if (s_sv_frame == SV_START_FRAME) {
            /* The only start of the module: once, after the first frames. It also writes enabled=1 (without it the
             * module ends at once). Nothing happens when it is not installed or blocked. PM's start of the module can
             * take about 10 s (console 2026-12-03): it runs on its own low-priority thread, the game thread never
             * waits for PM or AM. */
            ctrdk_supervisor_ensure_async(sv_ensure_done, (void*)(uintptr_t)s_sv_frame);
        }
        if (s_sv_frame == SV_START_FRAME || s_sv_frame == SV_START_FRAME + 60 || s_sv_frame == SV_START_FRAME + 420) {
            /* Evidence for a module that ends before its first log line: does its process exist, and how much
             * memory do the regions a sysmodule allocates from have left (svcGetSystemInfo 0: used bytes per region;
             * sizes from the kernel config page). */
            /* The module's progress without any service: each of its threads' priority is 0x30 + step
             * (libs/ctr-devkit/supervisor/main.c sv_prog). */
            {
                static u32 pids[96];
                s32 n = 0;
                char pl[160] = "not found";
                if (R_SUCCEEDED(svcGetProcessList(&n, pids, 96))) {
                    for (s32 i = 0; i < n; i++) {
                        Handle h;
                        if (R_FAILED(svcOpenProcess(&h, pids[i]))) {
                            continue;
                        }
                        s64 tid = 0;
                        if (R_SUCCEEDED(svcGetProcessInfo(&tid, h, 0x10001)) && (u64)tid == CTRDK_SV_TITLE_ID) {
                            u32 tids[8];
                            s32 nt = 0;
                            int k = snprintf(pl, sizeof(pl), "pid %lu threads", (unsigned long)pids[i]);
                            if (R_SUCCEEDED(svcGetThreadList(&nt, tids, 8, h))) {
                                for (s32 j = 0; j < nt && k < (int)sizeof(pl) - 16; j++) {
                                    Handle th;
                                    s32 prio = -1;
                                    if (R_SUCCEEDED(svcOpenThread(&th, h, tids[j]))) {
                                        svcGetThreadPriority(&prio, th);
                                        svcCloseHandle(th);
                                    }
                                    k += snprintf(pl + k, sizeof(pl) - k, " %lu:step%ld", (unsigned long)tids[j],
                                                  (long)(prio >= 0x30 ? prio - 0x30 : prio));
                                }
                            } else {
                                snprintf(pl + k, sizeof(pl) - k, " (list failed)");
                            }
                        }
                        svcCloseHandle(h);
                    }
                }
                PLOG_I("supervisor: frame %u: module %s", (unsigned)s_sv_frame, pl);
            }
            CtrdkSvStatus st;
            ctrdk_supervisor_status(&st);
            s64 used_sys = 0, used_base = 0;
            svcGetSystemInfo(&used_sys, 0, 2);
            svcGetSystemInfo(&used_base, 0, 3);
            u32 sz_sys = OS_KernelConfig->memregion_sz[1], sz_base = OS_KernelConfig->memregion_sz[2];
            PLOG_I("supervisor: frame %u: running %d (known %d) route %d block %d sd_cxi %d | SYSTEM free %ld KB of %lu, "
                   "BASE free %ld KB of %lu",
                   (unsigned)s_sv_frame, st.running, st.running_known, st.route, st.blocked, st.sd_cxi,
                   (long)(((s64)sz_sys - used_sys) >> 10), (unsigned long)(sz_sys >> 10),
                   (long)(((s64)sz_base - used_base) >> 10), (unsigned long)(sz_base >> 10));
        }
    }
    plat_devupdate_frame();
    s_last_poll = svcGetSystemTick(); /* an update pause (or a menu) inside the frame hook is not a hang: no gap warning */
    return aptMainLoop() ? 1 : 0;
}

/* A message the user must read: shown on the top screen until START (or
 * the HOME Menu). Works before and after the game set up the GPU. */
static void (*s_gpu_shutdown)(void);
void plat_set_gpu_shutdown(void (*fn)(void)) { s_gpu_shutdown = fn; }

/* The game's own GPU is not up: the probe and calibration modes run INSTEAD of the game (gfx only, no render thread, no
 * citro3d context), and before plat_gpu_init or after its shutdown (a message screen) nothing is registered. Anything
 * that would sync the render thread, record GPU work or grey the game's last frame checks this first (devupdate's
 * pause). Off the normal path: it is read at a pause, not per frame. */
int plat_no_game_gpu(void) {
    return s_gpu_shutdown == NULL || plat_gpuprobe_mode() || plat_calib_mode();
}
static void (*s_gpu_abort)(void);
void plat_set_gpu_abort(void (*fn)(void)) { s_gpu_abort = fn; }

/* The crash screen's version of message_screen's first step: citro3d and gfx
 * down so the consoles can take both screens, without waiting for the render
 * thread (it may be the one that crashed). */
void plat_crash_gpu_down(void) {
    void (*fn)(void) = s_gpu_abort != NULL ? s_gpu_abort : s_gpu_shutdown;
    s_gpu_abort = NULL;
    s_gpu_shutdown = NULL;
    if (fn != NULL) {
        fn();
    }
}

/* Normal exit. exit() runs the atexit handlers (ndsp, apt, gfx, soc), which
 * the raw svcExitProcess in plat_exit_process would skip. relaunch: ask APT
 * to start this app again when the process ends (the Homebrew Launcher may
 * ignore it and just return). */
static void (*s_quit_hooks[16])(void);
static int s_nquit_hooks;

void plat_quit_hook_add(void (*fn)(void)) {
    if (fn != NULL && s_nquit_hooks < 16) {
        s_quit_hooks[s_nquit_hooks++] = fn;
    }
}

/* The exit's steps with their times, written to lastexit.txt just before exit() and logged at the next boot
 * (a relaunch loses the RAM log): why a restart came back without its switches (2026-12-03). */
static char s_qx[1024];
static int s_qx_n;
static u64 s_qx_t0;
static void qx(const char* step) {
    if (s_qx_n < (int)sizeof(s_qx) - 48) {
        s_qx_n += snprintf(s_qx + s_qx_n, sizeof(s_qx) - s_qx_n, "%s %lu ms\n", step,
                           (unsigned long)((svcGetSystemTick() - s_qx_t0) / (SYSCLOCK_ARM11 / 1000u)));
    }
    /* Written after every step: an exit that dies on the way still leaves its last step on the card. */
    FILE* f = fopen("sdmc:/3ds/ttyd/lastexit.txt", "w");
    if (f != NULL) {
        fwrite(s_qx, 1, (size_t)s_qx_n, f);
        fclose(f);
    }
}

void plat_quit(int relaunch) {
    s_qx_t0 = svcGetSystemTick();
    s_qx_n = snprintf(s_qx, sizeof(s_qx), "plat_quit(%d)\n", relaunch);
    qx("start");
    plat_wd_quiesce();
    qx("wd_quiesce");
    /* The devupdate server first: its relaunch deadline (8 s, devupdate.c RELAUNCH_GRACE_S) must not fire while the
     * joins below run, or its recovery exit relaunches without the switches (console 2026-12-03: every restart came
     * back with args ""). */
    qx("devupdate_stop begin");
    plat_devupdate_stop();
    qx("devupdate_stop");
    /* Every thread the game made ends here, joined, so a relaunch (devupdate restart, Reboot Game) leaves none behind:
     * the APPLICATION resource limit counts the threads of every app process (console 2026-12-03: 0xC860180C at the
     * next start). The game side first (OS threads, gxback, card, ARQ, alarm: the quit hooks), then the plat side. */
    for (int i = 0; i < s_nquit_hooks; i++) {
        s_quit_hooks[i]();
    }
    qx("quit hooks");
    plat_console_halt(); /* the log writer must not print to the console once gfxExit has closed GSP */
    if (s_gpu_shutdown != NULL) {
        s_gpu_shutdown(); /* waits for the render thread, then C3D_Fini and gfxExit (a hung GPU: reset, gfxExit) */
        s_gpu_shutdown = NULL;
    }
    qx("gpu shutdown");
    plat_vblank_stop(); /* also when the GPU stayed up (hung): no thread may use GSP while exit() closes it */
    /* Every path, also the gpuprobe and calib modes (no gpu_shutdown registered) and a gpu_shutdown that ran
     * before: a GX queue still running is waited for, a hung GPU is reset, so the HOME Menu gets a working GPU.
     * A no-op after a clean gpu_shutdown (the queue is idle, gfx is down). */
    plat_gpu_exit_release("plat_quit");
    plat_gpu_stop_threads(); /* render thread (the GPU is down or parked) */
    plat_audio_stop();       /* audio thread, then the DSP (the atexit handler finds it done) */
    plat_job_stop();
    plat_disc_stop();
    qx("audio job disc");
    if (supervisor_wanted()) {
        ctrdk_supervisor_stop(3000); /* heartbeat and ensure threads; a start still inside PM is waited for up to 3 s */
    }
    plat_cpu_limit_restore();
    plat_sd_stop(); /* flushes first */
    qx("sd stop");
    plat_wd_stop_threads(); /* watchdog monitor and guard (the monitor was told to quit by plat_wd_quiesce) */
    plat_log_stop();
    qx("log stop");
    plat_threadreg_report(relaunch ? "relaunch" : "quit"); /* one line: all ended, or the names of those that did not */
    plat_log_crash_close();
    int rearm = relaunch ? plat_devupdate_rearm_relaunch() : 0;
    if (relaunch && !rearm) {
        aptSetChainloaderToSelf();
    }
    s_qx_n += snprintf(s_qx + s_qx_n, sizeof(s_qx) - s_qx_n, "chainloader %s\n", !relaunch ? "none" : rearm ? "devupdate args" : "self");
    qx("exit()");
    FILE* qf = fopen("sdmc:/3ds/ttyd/lastexit.txt", "w");
    if (qf != NULL) {
        fwrite(s_qx, 1, (size_t)s_qx_n, qf);
        fclose(qf);
    }
    exit(0);
}

void plat_shutdown(void) {
    PLOG_I("shutdown: the system asked the app to close");
    plat_quit(0);
}

static void message_screen(const char* text) {
    if (s_gpu_shutdown != NULL) {
        s_gpu_shutdown(); /* citro3d and gfx down, so the console can take the screen */
        s_gpu_shutdown = NULL;
    }
    plat_vblank_stop();
    gfxInitDefault();
    consoleInit(GFX_TOP, NULL);
    printf("\n  Paper Mario: The Thousand-Year Door\n  (3DS port v%s, build %s)\n\n", PORT3DS_VERSION, PORT3DS_BUILD_STRING);
    printf("%s\n\n  Press START to exit.\n", text);
    while (aptMainLoop()) {
        hidScanInput();
        if (hidKeysDown() & KEY_START) {
            break;
        }
        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }
    gfxExit();
}

void plat_user_error(const char* fmt, ...) {
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    PLOG_E("user error: %s", text);
    plat_log_stop();
    message_screen(text);
    plat_log_crash_close();
    exit(0);
}

extern char __end__[];
/* Measured 2026-11-27 (Azahar, release, pik_00/gor_01/usu_00/battle to frame 841, docs/PORT_3DS_GX_PERF.md "Heap
 * margin"): heap peak arena 57.5-59.3 MB with the default switches, 64.6-66.8 MB with C1, 67.8-71.7 MB with C3;
 * linear memory in use at most 22-26.6 MB (default), 28.2 MB (C3, pik_00). libctru gives the linear heap 32 MB. */
#define REQUIRED_HEAP (64u << 20)
#define REQUIRED_LINEAR (28u << 20)

int main(int argc, char** argv) {
    s_boot_tick = svcGetSystemTick();
    plat_threadreg_baseline(); /* libctru's own threads (APT) are not the game's */
    if ((u32)__end__ > 0x01000000u) {
        /* port_addr_impl.h: sound ids with flag bits (up to 0x07FFFFFF) must
         * not fall inside the executable image. The build checks the same
         * limit (tools/port3ds/check_image_end.py). */
        char text[160];
        snprintf(text, sizeof(text), "  Image ends at %08lx, limit 01000000\n  (PORT_IS_ADDR, sound-id flag bits).",
                 (unsigned long)(u32)__end__);
        message_screen(text);
        return 0;
    }

    bool n3ds = false;
    APT_CheckNew3DS(&n3ds);
    s_new3ds = n3ds ? 1 : 0;
    if (!s_new3ds) {
        message_screen("  This port needs a New 3DS, New 3DS XL\n  or New 2DS XL.");
        return 0;
    }
    osSetSpeedupEnable(true);

    mkdir("sdmc:/3ds", 0777);
    mkdir(DATA_DIR, 0777);
    if (chdir(DATA_DIR) != 0) {
        /* No SD card or a write-protected one: nothing can be logged. */
        message_screen("  The SD card cannot be used\n  (missing or write-protected).");
        return 0;
    }
    /* The Homebrew Launcher's netloader may not pass a "3dslink:" argv[0]; libctru's
     * __3dslink_host (the pushing host) is set whenever the launcher gave it. */
    s_netload = (argc > 0 && argv[0] != NULL && strncmp(argv[0], "3dslink:", 8) == 0) || __3dslink_host.s_addr != 0;
    plat_switches_load(argc, argv);
    plat_log_init(s_netload || plat_switch_has("livelog"));
    plat_crash_setup();
    plat_stack_register(0, "main", __stacksize__);
    PLOG_I("TTYD 3DS v%s build %s, switches \"%s\"", PORT3DS_VERSION, PORT3DS_BUILD_STRING, plat_switches_text());
    PLOG_I("boot: argc %d argv[0] \"%s\" 3dslink_host 0x%08lx netload %d", argc,
           (argc > 0 && argv[0] != NULL) ? argv[0] : "(null)", (unsigned long)__3dslink_host.s_addr, s_netload);
    /* svkillclear (Debug mode): remove both supervisor kill switches before supervisor_wanted() reads them, so a
     * supervised test can start without file-manager access to the SD card. */
    if (plat_devupdate_enabled() && plat_switch_has("svkillclear")) {
        int a = remove(DATA_DIR "/nosupervisor"), b = remove("sdmc:/3ds/ctrdk/nosupervisor");
        PLOG_I("boot: svkillclear: %s/nosupervisor %s, sdmc:/3ds/ctrdk/nosupervisor %s", DATA_DIR, a == 0 ? "removed" : "absent",
               b == 0 ? "removed" : "absent");
    }
    /* The explicit actions (svinstall, svuninstall, svclear) work in Debug mode without the opt-in switch; the
     * ensure and the heartbeat need it (supervisor_wanted). */
    int sv_action = plat_devupdate_enabled() &&
                    (plat_switch_has("svinstall") || plat_switch_has("svuninstall") || plat_switch_has("svclear"));
    if (supervisor_wanted() || sv_action) {
        /* Boot safety (docs/CTR_DEVKIT_PLAN.md "Supervisor: boot safety"): a module loader cannot load
         * stops the whole console, so every start is guarded by ctr-devkit (kill switch, a marker for a
         * start that never returned, a preflight). This app adds its own kill switch, nosupervisor in
         * its folder (sdmc:/3ds/ttyd/nosupervisor), and the switches:
         *   svuninstall  remove the supervisor (SD file and NAND title) before anything starts it;
         *   svclear      remove the block files (one more guarded try);
         *   svinstall    install (or update) from queue/ctrdk-supervisor.cia, then a guarded start:
         *                `devupdate.py files put ctrdk-supervisor.cia` then `devupdate.py restart "svinstall"`. */
        CtrdkSvStatus st;
        CtrdkSvResult res;
        if (plat_switch_has("svuninstall")) {
            ctrdk_supervisor_uninstall(&res);
            PLOG_I("boot: svuninstall: %s %08lx", res.stage ? res.stage : "ok", (unsigned long)res.result);
        }
        if (plat_switch_has("svclear")) {
            ctrdk_supervisor_clear_block();
            PLOG_I("boot: svclear: supervisor block files removed");
        }
        if (plat_switch_has("svinstall") && !supervisor_wanted()) {
            PLOG_I("boot: svinstall without the switch supervisor: installed only, nothing is started");
        }
        ctrdk_supervisor_status(&st);
        PLOG_I("boot: supervisor route %d (sd file %d, luma external modules %d, nand title %d) block %d %s",
               st.route, st.sd_cxi, st.luma_ext_modules, st.nand_installed, st.blocked, st.why);
        if (plat_switch_has("svinstall")) {
            u64 tid = 0;
            APT_GetProgramID(&tid);
            ctrdk_supervisor_install("sdmc:/3ds/ttyd/queue/ctrdk-supervisor.cia", tid, 0, &res);
            PLOG_I("boot: svinstall: %s %08lx%s", res.stage ? res.stage : "ok", (unsigned long)res.result,
                   res.reboot_needed ? " (installed, not started)" : "");
        }
        if (supervisor_wanted()) {
            /* No start at boot (incident 2026-12-03: PM and NS are busy with this app's own start then). The one
             * ensure() runs from plat_frame_poll after SV_START_FRAME game frames. */
            PLOG_I("boot: supervisor start deferred to game frame %d", SV_START_FRAME);
        }
    }

    plat_cpu_limit_init();
    /* After the core-1 limit: the SD worker is a thread on core 1 (include/plat/sdio.h). */
    plat_sd_start();
    /* Development tool mode (switch gpuprobe, dev builds only): the probe runs instead of the game. */
    int probe_mode = plat_gpuprobe_requested();
    int calib_mode = !probe_mode && plat_calib_requested(); /* switch calib: the CPU and memory benchmark instead of the game */
    plat_memplace_init(); /* the log queue lives in the placed memory */
    plat_log_start_writer();
    plat_crash_init();
    plat_devupdate_init();
    if (probe_mode) {
        plat_gpuprobe_mode_run(); /* never returns */
    }
    if (calib_mode) {
        plat_calib_mode_run(); /* never returns */
    }
    plat_memplace_report();

    /* libctru gives the heap and the linear heap whatever the APPLICATION
     * region leaves (a 3dsx gets the region of the title it runs in), so
     * check them against what the game takes at most (measured: see
     * plat_memory_log) instead of failing an allocation later. Switch
     * lowmem: try anyway. */
    PLOG_I("memory: APPLICATION region %lu KiB, heap %lu KiB, linear heap %lu KiB",
           (unsigned long)(osGetMemRegionSize(MEMREGION_APPLICATION) >> 10), (unsigned long)(__ctru_heap_size >> 10),
           (unsigned long)(__ctru_linear_heap_size >> 10));
    if ((__ctru_heap_size < REQUIRED_HEAP || __ctru_linear_heap_size < REQUIRED_LINEAR) && !plat_switch_has("lowmem")) {
        plat_user_error("  Not enough memory: heap %lu MB (needs %lu),\n  linear %lu MB (needs %lu).\n\n"
                        "  Install the CIA and start it from the\n  HOME Menu (or use the lowmem switch).",
                        (unsigned long)(__ctru_heap_size >> 20), (unsigned long)(REQUIRED_HEAP >> 20),
                        (unsigned long)(__ctru_linear_heap_size >> 20), (unsigned long)(REQUIRED_LINEAR >> 20));
    }

    plat_set_phase("game init");
    ttyd_main();
    plat_fatal("ttyd_main returned");
}
