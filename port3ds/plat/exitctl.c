/* The exit controller: the ONE place that ends this process (docs/archive/PORT_3DS_EXIT_ROOTCAUSE.md sections 7 to 13).
 *
 * ALL EXITS GO THROUGH HERE. Nothing else calls svcExitProcess, exit(), _exit(), aptExit, svcTerminateProcess,
 * PMAPP_TerminateTitle, NS_RebootToTitle, APT_HardwareResetAsync, PTMSYSM_Reboot/ShutdownAsync, svcKernelSetState,
 * aptSetChainloader*, a GPU reset (GSPGPU_ResetGpuCore, gpureset_core) or the GPU teardown (C3D_Fini, gfxExit, gspExit)
 * on an exit path. tools/port3ds/lint_sanity.py (rule "exitprim") fails the build when a file outside this one (and
 * the named library primitive files) does. A path that wants the process to end calls plat_exit_request (any thread,
 * any context, lock-free); the first request wins and a later one can only raise the flavour.
 *
 * Rules (section 7): one owner; no raw end; no end with GPU work outstanding (producers stopped or fenced off by
 * plat_gpu_closed, the GPU proven idle or reset, no GSP call in flight); every wait is a poll against svcGetSystemTick
 * with a bound, and a timeout advances the sequence exactly as success would (the flavour becomes RECOVERY, which adds
 * the GPU reset); no SD write and no CPU cap on the critical path; the same order for every path.
 *
 * The sequence, E0 to E9, runs on the controller thread (core 0, priority 0x18, above every app thread there). The
 * game thread that asks for an exit parks (plat_exit_now): no exit work runs on it. Each state's time and result go
 * to lastexit.txt through a handle opened at boot (FSFILE_Write, not stdio), at E0, E8 start, after E7, on a timeout
 * and in E9; the next boot logs it ("lastexit: ...") and says "incomplete, last state Ex" when E9 is missing.
 *
 * The GPU reset (E6): the decision comes from E5 alone, never from the flavour. A GPU proven idle is never reset (every
 * flavour: console 2026-12-05, every exit that reset an idle or merely slow GPU left the next process with a GPU that
 * answered the start-up probe but never finished a frame, until a power cycle; its own reset did not help). A reset runs
 * only when E5 timed out and the GPU did not move in the last 250 ms; only when
 * this process owns the GPU (gpuown_can_reset: state OWNED and the GSP right held) and on a helper thread bounded to
 * 300 ms. Never in HOME, an applet, the power menu or sleep (the exit then does no reset and no GPU wait at all).
 */
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <3ds.h>

#include "ctrdk/crash.h"
#include "ctrdk/devupdate.h"
#include "ctrdk/supervisor.h"
#include "gpuown.h"
#include "plat_internal.h"
#include "port3ds_build.h"

#define HARD_BOUND_MS 7000u
#define GUARD_MS (HARD_BOUND_MS + 3000u) /* the last resort (plat_exit_terminal) fires 3 s after the hard bound */
#define E1_MS 50u
#define E2_MS 1500u
#define E3_MS 1500u
#define E4_MS 300u
#define E5_HAPPY_MS 500u
#define E5_OTHER_MS 700u /* a recovery exit gives the GPU time to drain: a reset of a GPU that is only slow wedges the next boot */
#define E5_PROGRESS_MS 250u
#define E6_MS 300u
#define E7_MS 800u
#define E8_MS 700u
#define E9_APT_MS 1500u
#define E9_APT_GRACE_MS 1000u /* one more wait for an aptExit that ran past E9_APT_MS, before the process ends */
#define E9_PREP_MS 700u
#define E1_ARGS_MS 1200u /* the args file write (card), from E1 to before E8 */
#define TICKS_PER_MS (SYSCLOCK_ARM11 / 1000u)

extern void exitgpu_close(void);
extern void exitgpu_open_fences(void);
extern int exitgpu_idle(u32* done, u32* sub);
extern Result exitgpu_reset(void);
extern void exitgpu_release(int c3d_fini);
extern int plat_gpu_exit_inflight(void);
extern volatile int plat_gpu_closed;

/* ---- The request ---- */

enum { REQ_NONE = 0, REQ_FILLING = 1, REQ_READY = 2 };
static volatile uint32_t s_word; /* REQ_*: one CAS, the winner fills the record, then publishes */
static volatile uint32_t s_flavour; /* the highest flavour asked so far */
static struct {
    PlatExitReason reason;
    PlatExitTarget target;
    uint64_t title_id;
    char args[512];
    char by[16];
    uint32_t seq;
    int by_game;
} s_req;
static LightEvent s_ev;
static Thread s_ctl_thread;
static volatile int s_ctl_ready; /* the controller thread runs: requests are served there, else inline */
static volatile int s_running;   /* run() started */
static volatile int s_stop_game; /* E2: the game thread parks at its next frame */
static volatile int s_game_parked;
static volatile int s_exit_unowned; /* the exit began while the GPU was not owned: the guard uses the plain uptime */
static volatile uint32_t s_state_no; /* the state in progress (0 to 9), for the guard and the record */
static volatile int s_terminal;
static volatile int s_reset_started, s_release_started;
static volatile int s_extra_gfx; /* a boot-error screen made its own gfx reference */
static volatile int s_left_threads; /* joins that timed out while the exit ran */

static const char* const k_reason[PLAT_EXIT_REASONS] = {
    "HOME_EXIT", "POWER_OFF", "APT_EXIT", "REBOOT_GAME", "OPTIONS_RELAUNCH", "CHAINLOAD", "DEVUPDATE_RESTART",
    "DEVUPDATE_PUSH", "DEVUPDATE_LAUNCH", "DEVUPDATE_REBOOT", "SUPERVISOR", "CRASH", "FATAL", "HANG_REPORT",
    "RECOVERY_EXIT", "BOOT_ERROR", "TOOL_MODE", "TEST", "HANG_FRAME", "HANG_SLOW", "HANG_BOOT", "HANG_LOG", "HANG_GPU",
    "HANG_RECOVERY", "REBOOT"};
static const char* const k_flavour[] = {"HAPPY", "RESTART", "RECOVERY"};

static u64 tick(void) { return svcGetSystemTick(); }
static u32 ms_since(u64 t0) { return (u32)((tick() - t0) / TICKS_PER_MS); }

static __thread int t_game_thread;
#define MAX_GAME_HANDLES 24
static Handle s_game_handles[MAX_GAME_HANDLES];
static volatile int s_n_game_handles;
void plat_exit_mark_game_thread(void) {
    if (!t_game_thread) {
        int slot = __atomic_fetch_add(&s_n_game_handles, 1, __ATOMIC_ACQ_REL);
        if (slot < MAX_GAME_HANDLES) {
            Handle h = 0;
            if (R_SUCCEEDED(svcDuplicateHandle(&h, CUR_THREAD_HANDLE))) {
                s_game_handles[slot] = h;
            }
        }
    }
    t_game_thread = 1;
}

/* A hung game thread (spinning in user mode) must not take core time from the work that ends the process: every thread
 * that runs game code goes to the lowest priority (0x3F) once the exit knows the game is dead. A spinning thread cannot
 * be stopped on this console, but at 0x3F it only runs when nothing else on its core is ready. */
static void demote_game_threads(void) {
    int n = __atomic_load_n(&s_n_game_handles, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n && i < MAX_GAME_HANDLES; i++) {
        if (s_game_handles[i] != 0) {
            svcSetThreadPriority(s_game_handles[i], 0x3F);
        }
    }
}
int plat_exit_is_game_thread(void) { return t_game_thread; }

int plat_exit_active(void) { return __atomic_load_n(&s_word, __ATOMIC_ACQUIRE) != REQ_NONE; }

static void raise_flavour(uint32_t f) {
    uint32_t cur = __atomic_load_n(&s_flavour, __ATOMIC_ACQUIRE);
    while (f > cur && !__atomic_compare_exchange_n(&s_flavour, &cur, f, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    }
}

static void plat_exit_run(void);

void plat_exit_request(PlatExitReason reason, PlatExitFlavour flavour, PlatExitTarget target, uint64_t title_id,
                       const char* args) {
    if (reason >= PLAT_EXIT_REASONS) {
        reason = PLAT_EXIT_TEST;
    }
    uint32_t none = REQ_NONE;
    if (!__atomic_compare_exchange_n(&s_word, &none, REQ_FILLING, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        raise_flavour((uint32_t)flavour); /* a second request only raises the severity */
        return;
    }
    s_req.reason = reason;
    s_req.target = target;
    s_req.title_id = title_id;
    s_req.args[0] = '\0';
    if (args != NULL) {
        snprintf(s_req.args, sizeof(s_req.args), "%s", args);
    }
    s_req.by_game = plat_exit_is_game_thread();
    snprintf(s_req.by, sizeof(s_req.by), "%s", s_req.by_game ? "game" : plat_thread_name_self());
    raise_flavour((uint32_t)flavour);
    __atomic_store_n(&s_word, REQ_READY, __ATOMIC_RELEASE);
    LightEvent_Signal(&s_ev);
    if (!__atomic_load_n(&s_ctl_ready, __ATOMIC_ACQUIRE)) {
        /* Early boot or a failed thread create: no controller thread. The requester runs the sequence itself; it
         * is the only exit there is (the first request won), and it is not the game thread's work to hold a lock. */
        if (s_req.by_game) {
            __atomic_store_n(&s_game_parked, 1, __ATOMIC_RELEASE);
        }
        plat_exit_run();
    }
}

void plat_exit_park_self(void) {
    if (!plat_no_game_gpu()) {
        plat_gpu_sync(); /* the render thread has run everything this thread recorded (bounded, plat_gpu_closed ends it) */
    }
    __atomic_store_n(&s_game_parked, 1, __ATOMIC_RELEASE);
    for (;;) {
        svcSleepThread(100000000LL);
    }
}

void plat_exit_now(PlatExitReason reason, PlatExitFlavour flavour, PlatExitTarget target, uint64_t title_id,
                   const char* args) {
    plat_exit_request(reason, flavour, target, title_id, args);
    plat_exit_park_self();
    for (;;) {
    }
}

void plat_shutdown(void) {
    PLOG_I("shutdown: the system asked the app to close (aptShouldClose %d, active %d, jump-to-home %d, gpu %s)",
           (int)aptShouldClose(), (int)aptIsActive(), (int)aptShouldJumpToHome(), gpuown_name(gpuown_state()));
    plat_exit_now(PLAT_EXIT_APT_EXIT, PLAT_EXIT_HAPPY, PLAT_EXIT_T_NONE, 0, NULL);
}

/* The game thread's frame boundary (plat_frame_poll): an exit by another thread is under way, so this thread stops
 * here, after its GPU work is synced. */
void plat_exit_frame_check(void) {
    if (__atomic_load_n(&s_word, __ATOMIC_ACQUIRE) != REQ_NONE && s_req.by_game == 0) {
        plat_exit_park_self();
    }
}
int plat_exit_stop_game_requested(void) { return __atomic_load_n(&s_stop_game, __ATOMIC_ACQUIRE); }

/* ---- The record (lastexit.txt) ---- */

static char s_rec[2304];
static int s_rec_n;
static Handle s_fh;
static int s_fh_ok;
static u64 s_t0;

static void rec(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void rec(const char* fmt, ...) {
    if (s_rec_n >= (int)sizeof(s_rec) - 4) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s_rec + s_rec_n, sizeof(s_rec) - (size_t)s_rec_n - 2, fmt, ap);
    va_end(ap);
    if (n > 0) {
        s_rec_n += n;
        s_rec[s_rec_n++] = '\n';
        s_rec[s_rec_n] = '\0';
        PLOG_I("exit: %.*s", n, s_rec + s_rec_n - 1 - n); /* the same line to the live log */
    }
}

/* The card may be what hangs (a stuck log writer, a hang class "log", the terminal path): then the record is written by
 * a bounded helper, and after one miss not at all, so the exit never waits on the card. 0 normal, 1 bounded, 2 given up. */
static volatile int s_sd_suspect;
static int run_bounded(void (*fn)(void*), void* arg, uint32_t ms, uint32_t stack);
void plat_exit_sd_suspect(void) {
    if (__atomic_load_n(&s_sd_suspect, __ATOMIC_ACQUIRE) == 0) {
        __atomic_store_n(&s_sd_suspect, 1, __ATOMIC_RELEASE);
    }
}

/* FSFILE_Write at offset 0 and SetSize: one IPC call each, no stdio, no lock of ours. */
static void rec_fs_write(void* p) {
    (void)p;
    u32 written = 0;
    FSFILE_SetSize(s_fh, (u64)s_rec_n);
    FSFILE_Write(s_fh, &written, 0, s_rec, (u32)s_rec_n, FS_WRITE_FLUSH);
}
static void rec_write(void) {
    const int mode = __atomic_load_n(&s_sd_suspect, __ATOMIC_ACQUIRE);
    /* The live log first: its writer lags up to 275 ms, and the next step may end the whole console. */
    if (mode == 0) {
        plat_log_flush_now();
    }
    if (!s_fh_ok || mode == 2) {
        return;
    }
    if (mode == 0) {
        rec_fs_write(NULL);
    } else if (!run_bounded(rec_fs_write, NULL, 150, 8 * 1024)) {
        __atomic_store_n(&s_sd_suspect, 2, __ATOMIC_RELEASE); /* the card does not answer: no more writes */
    }
}

/* The previous run's record, logged at boot (a relaunch loses the RAM log), and the handle for this run's. */
void plat_exit_init(void) {
    static int s_done;
    if (s_done) {
        return;
    }
    s_done = 1;
    LightEvent_Init(&s_ev, RESET_ONESHOT);
    FILE* f = fopen("sdmc:/3ds/ttyd/lastexit.txt", "r");
    if (f != NULL) {
        char line[200];
        int last_state = -1, complete = 0, any = 0;
        while (fgets(line, sizeof(line), f) != NULL) {
            line[strcspn(line, "\n")] = '\0';
            PLOG_I("lastexit: %s", line);
            any = 1;
            if (line[0] == 'E' && line[1] >= '0' && line[1] <= '9') {
                last_state = line[1] - '0';
                if (last_state == 9) {
                    complete = 1;
                }
            }
        }
        fclose(f);
        if (any && !complete) {
            PLOG_W("lastexit: incomplete, last state %s%d", last_state >= 0 ? "E" : "none ", last_state >= 0 ? last_state : 0);
        }
    }
    FS_Archive ar;
    if (R_SUCCEEDED(FSUSER_OpenArchive(&ar, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, "")))) {
        FS_Path p = fsMakePath(PATH_ASCII, "/3ds/ttyd/lastexit.txt");
        /* no truncate: the old record stays until E0 writes the new one */
        if (R_SUCCEEDED(FSUSER_OpenFile(&s_fh, ar, p, FS_OPEN_WRITE | FS_OPEN_CREATE, 0))) {
            s_fh_ok = 1;
        }
    }
    if (!s_fh_ok) {
        PLOG_W("exit: lastexit.txt cannot be opened for writing: no exit record this run");
    }
    s_ctl_thread = NULL;
}

/* ---- Budgets: every join and flush on the exit path clamps to the state in progress ---- */

static volatile u64 s_budget_end; /* tick at which the state in progress ends; 0: none */

uint32_t plat_exit_clamp_ms(uint32_t ms) {
    u64 end = __atomic_load_n(&s_budget_end, __ATOMIC_ACQUIRE);
    if (end == 0) {
        return ms;
    }
    u64 now = tick();
    uint32_t left = now >= end ? 1u : (uint32_t)((end - now) / TICKS_PER_MS) + 1u;
    return left < ms ? left : ms;
}
void plat_exit_note_left_thread(void) { __atomic_fetch_add(&s_left_threads, 1, __ATOMIC_ACQ_REL); }

/* ---- Bounded helpers ---- */

typedef struct {
    void (*fn)(void*);
    void* arg;
    volatile int done;
} Job;

static void job_main(void* p) {
    Job* j = p;
    j->fn(j->arg);
    __atomic_store_n(&j->done, 1, __ATOMIC_RELEASE);
}

/* Runs fn(arg) on a helper thread and polls its done flag against the system tick for at most ms. 1 when it
 * finished. The helper is left when it did not (it may be inside a service call). With no thread to be had, fn
 * runs inline (the controller's guard is then the bound). */
static Job* job_start(void (*fn)(void*), void* arg, uint32_t stack, Thread* out) {
    static Job s_jobs[8];
    static volatile uint32_t s_nj;
    Job* j = &s_jobs[__atomic_fetch_add(&s_nj, 1, __ATOMIC_ACQ_REL) % 8u]; /* static: a left helper still writes its flag */
    j->fn = fn;
    j->arg = arg;
    j->done = 0;
    Thread t = threadCreate(job_main, j, stack, 0x19, -2, false);
    if (t == NULL) {
        t = threadCreate(job_main, j, stack, 0x19, 0, false);
    }
    if (t == NULL) {
        fn(arg); /* no thread to be had: inline (the guard is then the bound) */
        j->done = 1;
    }
    *out = t;
    return j;
}
static void job_reap(Job* j, Thread t) {
    if (t != NULL && __atomic_load_n(&j->done, __ATOMIC_ACQUIRE)) {
        threadJoin(t, 100000000ULL);
        threadFree(t);
    }
}
static int run_bounded(void (*fn)(void*), void* arg, uint32_t ms, uint32_t stack) {
    Thread t;
    Job* j = job_start(fn, arg, stack, &t);
    u64 t0 = tick();
    while (!__atomic_load_n(&j->done, __ATOMIC_ACQUIRE) && ms_since(t0) < ms) {
        svcSleepThread(1000000LL);
    }
    int ok = __atomic_load_n(&j->done, __ATOMIC_ACQUIRE);
    job_reap(j, t);
    return ok;
}

/* ---- The quit hooks (the game side's thread stops) ---- */

static void (*s_quit_hooks[16])(void);
static int s_nquit_hooks;
void plat_quit_hook_add(void (*fn)(void)) {
    if (fn != NULL && s_nquit_hooks < 16) {
        s_quit_hooks[s_nquit_hooks++] = fn;
    }
}

/* ---- The states ---- */

static int s_cur_state;
static u64 s_state_t0;
static void state_begin(int n, uint32_t bound_ms) {
    s_cur_state = n;
    __atomic_store_n(&s_state_no, (uint32_t)n, __ATOMIC_RELEASE);
    s_state_t0 = tick();
    __atomic_store_n(&s_budget_end, bound_ms ? s_state_t0 + (u64)bound_ms * TICKS_PER_MS : 0, __ATOMIC_RELEASE);
}
static void to_recovery(void) { raise_flavour(PLAT_EXIT_RECOVERY); }

static int game_parked_now(void) {
    return __atomic_load_n(&s_game_parked, __ATOMIC_ACQUIRE) || plat_devupdate_game_paused();
}

typedef struct {
    int c3d_fini;
} ReleaseArg;
static void job_release(void* p) { exitgpu_release(((ReleaseArg*)p)->c3d_fini); }
static void job_reset(void* p) {
    Result* rc = p;
    *rc = exitgpu_reset();
}

static volatile const char* s_services_stage = "-";
static void job_services(void* p) {
    (void)p;
    s_services_stage = "audio";
    plat_audio_stop();
    s_services_stage = "job";
    plat_job_stop();
    s_services_stage = "disc";
    plat_disc_stop();
    s_services_stage = "supervisor";
    if (plat_supervisor_link()) {
        ctrdk_supervisor_stop(300);
    }
    s_services_stage = "cpu limit";
    plat_cpu_limit_restore();
    s_services_stage = "sd stop";
    plat_sd_stop();
    s_services_stage = "thread report";
    plat_threadreg_report("exit");
    s_services_stage = "log stop";
    plat_log_stop();
    s_services_stage = "log close";
    plat_log_crash_close();
    s_services_stage = "done";
}

static void job_devupdate(void* p) {
    (void)p;
    plat_devupdate_stop(); /* its own helper: the server's join must not wait behind the audio and SD stops */
}

/* The relaunch decision and the args file, at E1 (the request is known; the card is still in use). The next launch's
 * switches are set in memory here; the file is written by a helper (raw FS calls) that runs next to E2 to E7 and is
 * collected before E8 stops the card. E9 then only sets the chainloader (no I/O). */
static int s_want_args; /* the next launch needs the args file and the chainloader args */
static volatile int s_args_rc; /* devupdate_write_args_file result; INT_MIN: not finished */
static volatile uint32_t s_args_ms;
static Job* s_args_job;
static Thread s_args_thr;

/* A process that NS_RebootToTitle started has no HOME Menu in the system: an application jump (the aptExit chainload)
 * from it hangs the whole console (builds #1343 and #1359). Its relaunches go through NS_RebootToTitle again. */
static int s_ns_reroute;
static uint64_t s_ns_reroute_tid;

static void decide_relaunch(void) {
    s_want_args = 0;
    s_ns_reroute = 0;
    switch (s_req.target) {
    case PLAT_EXIT_T_DEVUPDATE: s_want_args = 1; break;
    case PLAT_EXIT_T_SELF:
        if (s_req.args[0] != '\0') {
            devupdate_set_next_args(s_req.args);
            s_want_args = 1;
        } else if (devupdate_relaunch_requested()) {
            s_want_args = 1;
        }
        break;
    default: break;
    }
    if (devupdate_launched_by_ns_reboot() && s_req.target != PLAT_EXIT_T_NONE) {
        s_ns_reroute = 1;
        s_ns_reroute_tid = s_req.target == PLAT_EXIT_T_TITLE ? s_req.title_id :
                           s_req.target == PLAT_EXIT_T_SELF ? devupdate_title_id() : devupdate_next_title();
    }
}

static void job_args(void* p) {
    u64 t0 = *(u64*)p;
    s_args_rc = devupdate_write_args_file();
    s_args_ms = ms_since(t0);
}

static u64 s_args_t0;
static void args_start(void) {
    s_args_rc = INT_MIN;
    if (s_want_args) {
        s_args_t0 = tick();
        s_args_job = job_start(job_args, &s_args_t0, 16 * 1024, &s_args_thr);
    }
}

/* Before E8: the args file must be on the card (or recorded as not) before the card stops. Bounded. */
static void args_collect(void) {
    if (!s_want_args) {
        return;
    }
    while (!__atomic_load_n(&s_args_job->done, __ATOMIC_ACQUIRE) && ms_since(s_args_t0) < E1_ARGS_MS) {
        svcSleepThread(1000000LL);
    }
    if (__atomic_load_n(&s_args_job->done, __ATOMIC_ACQUIRE)) {
        rec("E7 args file %s %d (bytes written, or error code) %lu ms", s_args_rc > 0 ? "ok" : "FAILED", s_args_rc, (unsigned long)s_args_ms);
    } else {
        rec("E7 args file no answer %u ms (left)", (unsigned)E1_ARGS_MS);
    }
    rec_write();
    job_reap(s_args_job, s_args_thr);
}

static volatile const char* s_prep_stage = "-";
static void job_prepare(void* p) {
    (void)p;
    s_prep_stage = "chainloader";
    if (s_ns_reroute) {
        /* No chainloader: if the NS reboot fails, aptExit must not start an application jump without a HOME Menu */
        s_prep_stage = "done";
        return;
    }
    switch (s_req.target) {
    case PLAT_EXIT_T_DEVUPDATE: devupdate_set_chainloader(); break;
    case PLAT_EXIT_T_SELF:
        if (s_want_args) {
            devupdate_set_chainloader();
        } else {
            aptSetChainloaderToSelf();
        }
        break;
    case PLAT_EXIT_T_TITLE: aptSetChainloader(s_req.title_id, MEDIATYPE_SD); break;
    default: break;
    }
    s_prep_stage = "done";
}

static volatile int s_apt_done;
static void job_aptexit(void* p) {
    (void)p;
    aptExit();
    __atomic_store_n(&s_apt_done, 1, __ATOMIC_RELEASE);
}

extern void (*__system_retAddr)(void);
static volatile int s_sys_close; /* aptShouldClose when the final step began: the system waits for APT_CloseApplication */
static void job_closeapp(void* p) {
    (void)p;
    if (__system_retAddr != NULL) {
        __system_retAddr(); /* libctru aptExitProcess = APT_CloseApplication(NULL, 0, 0); aptExit set it (apt.c) */
    }
}
static void end_process(const char* why) __attribute__((noreturn));
static void end_process(const char* why) {
    (void)why;
    svcExitProcess();
    for (;;) {
    }
}

/* The last state; also the tail of the terminal path. aptExit is bounded by this controller (it tells APT the
 * application closes and runs the chainloader); then the process ends: the GPU is idle or reset and released. */
static void final_exit(int reboot) {
    plat_a9hb_exit(); /* switch a9hb: the clean-exit value 1 (idempotent; the normal and the terminal path both end here) */
    if (reboot) {
        Result r = devupdate_reboot_own_title(s_ns_reroute ? s_ns_reroute_tid : devupdate_title_id());
        rec("E9 reboot NS_RebootToTitle rc %08lx", (unsigned long)r);
        rec_write();
        if (R_SUCCEEDED(r)) {
            u64 t = tick();
            while (ms_since(t) < 15000u) {
                svcSleepThread(50000000LL); /* the console goes down; a bounded poll, then the second step */
            }
        }
        Result h = devupdate_hardware_reset();
        rec("E9 reboot APT_HardwareResetAsync rc %08lx", (unsigned long)h);
        rec_write();
    }
    s_apt_done = 0;
    s_sys_close = aptShouldClose();
    rec("E9 aptExit begin (system close %d)", (int)s_sys_close);
    rec_write();
    demote_game_threads(); /* whatever the game threads still do, the APT work below gets the core first */
    run_bounded(job_aptexit, NULL, E9_APT_MS, 16 * 1024);
    if (!__atomic_load_n(&s_apt_done, __ATOMIC_ACQUIRE)) {
        /* aptExit is still in flight (the timeout does not stop its helper thread). svcExitProcess now would end the
         * process in the middle of the APT close, and the HOME Menu never gets control back (console 2026-12-05, build
         * #1334, after a spin hang). One more bounded wait for the same call; the record says which way it went. */
        u64 g0 = tick();
        while (!__atomic_load_n(&s_apt_done, __ATOMIC_ACQUIRE) && ms_since(g0) < E9_APT_GRACE_MS) {
            svcSleepThread(2000000LL);
        }
        if (__atomic_load_n(&s_apt_done, __ATOMIC_ACQUIRE)) {
            rec("E9 aptExit returned late (%u ms after the bound)", (unsigned)ms_since(g0));
        } else {
            rec("E9 aptExit did not return in %u + %u ms: svcExitProcess", (unsigned)E9_APT_MS, (unsigned)E9_APT_GRACE_MS);
        }
        rec_write();
    }
    if (s_sys_close && !reboot && !s_ns_reroute && __atomic_load_n(&s_apt_done, __ATOMIC_ACQUIRE)) {
        /* libctru's normal exit calls __system_retAddr (APT_CloseApplication) after aptExit (ctru_exit.c); svcExitProcess
         * skipped it. For a close the system ordered (power off, HOME close) NS waits for it. */
        rec("E9 APT_CloseApplication (retAddr %s)", __system_retAddr != NULL ? "set" : "none");
        rec_write();
        int ok = run_bounded(job_closeapp, NULL, 800, 16 * 1024);
        rec("E9 APT_CloseApplication %s", ok ? "returned" : "no answer in 800 ms");
        rec_write();
    }
    end_process("final");
}

static char s_pre[200]; /* the power-off watch's first sight of the close request */
static void run_states(void) {
    s_t0 = tick();
    s_state_t0 = s_t0;
    GpuOwnState own0 = gpuown_state();
    s_exit_unowned = own0 != GPUOWN_OWNED;
    u32 up_ms = plat_uptime_ms();
    s_rec_n = 0;
    s_rec[0] = '\0';
    rec("exit #%lu build %s reason %s flavour %s by %s uptime %lu ms own %s", (unsigned long)(++s_req.seq),
        PORT3DS_BUILD_STRING, k_reason[s_req.reason], k_flavour[s_flavour], s_req.by, (unsigned long)up_ms, gpuown_name(own0));
    if (s_pre[0] != '\0') {
        rec("%s", s_pre);
    }
    rec("E0 apt: close %d active %d jump-to-home %d, game thread %s", (int)aptShouldClose(), (int)aptIsActive(),
        (int)aptShouldJumpToHome(), s_req.by_game ? "asked" : "did not ask");
    rec_write();

    /* E1 DISARM: every other killer off; the core-1 limit back to the game value (no 30 % cap on the exit path) */
    state_begin(1, E1_MS);
    devupdate_exit_begin();
    crash_exit_mode();
    plat_a9hb_exit(); /* switch a9hb: the exit has begun, the heartbeat stops by design: write the clean-exit value 1 now */
    crash_guard_arm("exit controller", GUARD_MS);
    plat_cpu_limit_game();
    decide_relaunch();
    args_start();
    if (own0 != GPUOWN_OWNED) {
        /* Suspended (HOME Menu Close, an applet, sleep): no GPU fence can complete, so no thread may wait for one in E2 or E3 */
        exitgpu_open_fences();
        rec("E1 not owned (%s): GPU fences opened, no thread waits for the GPU", gpuown_name(own0));
    }
    rec("E1 disarm ok %lu ms", (unsigned long)ms_since(s_state_t0));
    rec_write();

    /* E2 STOP_GAME: the game thread parks at its next frame end (or already parked: the requester, an update pause) */
    state_begin(2, E2_MS);
    __atomic_store_n(&s_stop_game, 1, __ATOMIC_RELEASE);
    /* A crash, a fatal, a watchdog report or a recovery exit: the crashed or hung game thread will not reach a frame end
     * (it waits in the crash screen or spins). It is not waited for; plat_gpu_closed fences it off the GPU (E4). */
    const int dead_game = s_req.reason == PLAT_EXIT_CRASH || s_req.reason == PLAT_EXIT_FATAL ||
                          s_req.reason == PLAT_EXIT_WATCHDOG || s_req.reason == PLAT_EXIT_RECOVERY_EXIT ||
                          s_req.reason == PLAT_EXIT_HANG_FRAME || s_req.reason == PLAT_EXIT_HANG_BOOT ||
                          s_req.reason == PLAT_EXIT_HANG_GPU || s_req.reason == PLAT_EXIT_HANG_RECOVERY;
    /* The exit began away from the app (HOME Menu, power-off dialog, applet, sleep) and not by the game thread: that thread
     * is inside libctru's aptMainLoop, blocked until the HOME Menu sends a wake parameter, and a power-off may never
     * send one. It will not reach a frame end, and it holds no GPU work (the suspend hook closed it). Short wait only
     * (it may be one frame from parking), no recovery flavour for it. */
    const int away_game = !dead_game && own0 != GPUOWN_OWNED && !s_req.by_game;
    const uint32_t e2_wait = away_game ? 300u : E2_MS;
    while (!dead_game && !game_parked_now() && ms_since(s_state_t0) < e2_wait) {
        svcSleepThread(2000000LL);
    }
    if (away_game && !game_parked_now()) {
        demote_game_threads();
        rec("E2 stop_game not waited for (away: %s, the game thread is blocked in the APT wait; fenced by gpu_closed)",
            gpuown_name(own0));
        rec_write();
    } else if (dead_game) {
        demote_game_threads();
        rec("E2 stop_game not waited for (%s: the game thread is crashed or hung; fenced by gpu_closed)", k_reason[s_req.reason]);
        rec_write();
    } else if (game_parked_now()) {
        rec("E2 stop_game ok %lu ms (parked at frame %lu)", (unsigned long)ms_since(s_state_t0), (unsigned long)plat_wd_frames());
        rec_write();
    } else {
        to_recovery();
        rec("E2 stop_game timeout %u ms (game thread in phase \"%s\", frame %lu)", (unsigned)E2_MS, plat_get_phase(),
            (unsigned long)plat_wd_frames());
        rec_write();
    }

    /* E3 STOP_PRODUCERS: OS host threads, gx_split decode, the render thread, card, ARQ, alarm */
    state_begin(3, E3_MS);
    __atomic_store_n(&s_left_threads, 0, __ATOMIC_RELEASE);
    if (own0 == GPUOWN_OWNED && !game_parked_now()) {
        /* A hung or crashed game thread (E2 did not wait for it, or timed out): the decode thread and the render thread may
         * wait for a GPU fence that the dead game thread will never feed. Open the fences now (same as for a suspended exit)
         * so that every wait in them ends and the joins below succeed. */
        exitgpu_open_fences();
        rec("E3 game thread not parked: GPU fences opened so the producers can leave");
    }
    for (int i = 0; i < s_nquit_hooks; i++) {
        s_quit_hooks[i]();
    }
    plat_gpu_stop_threads();
    int left = __atomic_load_n(&s_left_threads, __ATOMIC_ACQUIRE);
    if (left == 0 && ms_since(s_state_t0) < E3_MS) {
        rec("E3 producers ok %lu ms (%d hooks, render ok)", (unsigned long)ms_since(s_state_t0), s_nquit_hooks);
        rec_write();
    } else {
        char names[64];
        plat_exit_left_names(names, sizeof(names));
        if (plat_gpu_left_render()) {
            size_t nl = strlen(names);
            snprintf(names + nl, sizeof(names) - nl, "%srender", nl ? " " : "");
        }
        demote_game_threads(); /* a game thread the joins could not end (a spin): lowest priority for the rest of the exit */
        to_recovery();
        rec("E3 producers timeout %lu ms (%d threads left running: %s)", (unsigned long)ms_since(s_state_t0), left,
            names[0] != '\0' ? names : "render thread");
        rec_write();
    }

    /* E4 SET gpu_closed: no app thread starts a GPU or GSP call from here; the vblank thread stops */
    state_begin(4, E4_MS);
    plat_console_halt(); /* the log writer must not print to the console once gfxExit has closed GSP */
    exitgpu_close();
    plat_vblank_stop();
    rec("E4 gpu_closed %lu ms (vblank stopped)", (unsigned long)ms_since(s_state_t0));
    rec_write();
    if (left > 0) {
        /* A thread E3 left was waiting for something the close ends (a GPU fence): it must be gone before gsp is released and
         * the process ends. A thread on core 2 that still runs while the kernel tears the process down faulted the console
         * (2026-12-05). One bounded join for all of them. */
        char names[64];
        names[0] = '\0';
        state_begin(4, 1300u);
        int still = plat_exit_rejoin_left(1000u, names, sizeof(names));
        still += plat_gpu_rejoin_threads(300u, names, sizeof(names));
        if (still == 0) {
            rec("E4 left threads ended after the close (%lu ms)", (unsigned long)ms_since(s_state_t0));
        } else {
            to_recovery();
            rec("E4 %d left threads still run after the close: %s", still, names);
        }
        rec_write();
    }

    /* E5 GPU_IDLE: polled against the tick. Not owned (HOME, an applet, sleep): no GPU wait at all. */
    int owned = gpuown_can_reset();
    int idle = 0;
    u32 done = 0, sub = 0;
    int gpu_moving = 0; /* E5 timed out but the done sequence moved in the last E5_PROGRESS_MS: slow, not hung */
    uint32_t e5_bound = s_flavour == PLAT_EXIT_HAPPY ? E5_HAPPY_MS : E5_OTHER_MS;
    state_begin(5, e5_bound);
    if (!owned) {
        rec("E5 gpu_idle skipped (not owned: %s)", gpuown_name(gpuown_state()));
    } else {
        u32 last_done = 0;
        u64 last_move = s_state_t0;
        int first = 1;
        while (!(idle = exitgpu_idle(&done, &sub)) && ms_since(s_state_t0) < e5_bound) {
            if (first || done != last_done) {
                last_done = done;
                last_move = tick();
                first = 0;
            }
        }
        if (!idle && done != last_done) {
            last_move = tick();
        }
        gpu_moving = !idle && (tick() - last_move) < (u64)E5_PROGRESS_MS * TICKS_PER_MS;
        if (idle) {
            rec("E5 gpu_idle ok %lu ms (done %lu = submitted %lu)", (unsigned long)ms_since(s_state_t0), (unsigned long)done,
                (unsigned long)sub);
            rec_write();
        } else {
            to_recovery();
            rec("E5 gpu_idle timeout %u ms (done %lu submitted %lu)", (unsigned)e5_bound, (unsigned long)done, (unsigned long)sub);
            rec_write();
        }
    }

    /* E6 GPU_RESET: every flavour but a happy exit with an idle GPU; only when owned; bounded helper */
    state_begin(6, E6_MS);
    int reset_done = 0;
    /* Policy (section 13, flagged for the owner): the reset runs only when the GPU is NOT proven idle (E5 timed out) or the
     * flavour is RECOVERY. A RESTART (devupdate, Reboot Game, Options relaunch) with a proven idle GPU skips it like a
     * happy exit: GSPGPU_ResetGpuCore on a healthy GPU is not a no-op, and it is the one new step against the old exit
     * path that worked (that path never reset a healthy GPU) when build #1269 stopped the console in the first gate. */
    if (idle) {
        rec("E6 reset skipped (%s, GPU proven idle: a reset of an idle GPU wedges the next process)", k_flavour[s_flavour]);
        rec_write();
    } else if (gpu_moving) {
        rec("E6 reset skipped (%s, GPU not idle but still finishing work: done %lu submitted %lu)", k_flavour[s_flavour],
            (unsigned long)done, (unsigned long)sub);
        rec_write();
    } else if (!gpuown_can_reset()) {
        rec("E6 reset skipped (not owned: %s)", gpuown_name(gpuown_state()));
    } else if (__atomic_exchange_n(&s_reset_started, 1, __ATOMIC_ACQ_REL)) {
        rec("E6 reset skipped (the terminal path made it)");
    } else {
        Result rc = (Result)0xFFFFFFFFu;
        rec("E6 reset begin (flavour %s, idle %d)", k_flavour[s_flavour], idle);
        rec_write(); /* an exit that dies inside the reset still says so */
        if (run_bounded(job_reset, &rc, E6_MS, 16 * 1024)) {
            reset_done = 1;
            rec("E6 reset done rc %08lx in %lu ms", (unsigned long)rc, (unsigned long)ms_since(s_state_t0));
        } else {
            to_recovery();
            rec("E6 reset no answer %u ms (gsp)", (unsigned)E6_MS);
        }
        rec_write();
    }

    /* E7 GSP_RELEASE: C3D_Fini only after a proven idle GPU on a happy exit; else the queue is unbound; then gfxExit */
    state_begin(7, E7_MS);
    ReleaseArg ra = {idle && !reset_done && owned};
    int rel_ok = 1;
    rec("E7 gsp release begin (c3d_fini %s)", ra.c3d_fini ? "yes" : "no");
    rec_write();
    if (!__atomic_exchange_n(&s_release_started, 1, __ATOMIC_ACQ_REL)) {
        rel_ok = run_bounded(job_release, &ra, E7_MS, 32 * 1024);
    }
    if (s_extra_gfx) {
        gfxExit(); /* the boot-error screen's own gfx reference */
        s_extra_gfx = 0;
    }
    if (!rel_ok) {
        to_recovery();
    }
    /* rule 3: not while a GSP call is in flight; up to the hard bound, then GSP itself is hung (section 9.4) */
    while (plat_gpu_exit_inflight() > 0 && ms_since(s_t0) < HARD_BOUND_MS) {
        svcSleepThread(2000000LL);
    }
    int inflight = plat_gpu_exit_inflight();
    gpuown_close();
    if (inflight > 0) {
        rec("E7 gsp: no answer (in-flight %d at %lu ms)", inflight, (unsigned long)ms_since(s_t0));
    } else {
        rec("E7 gsp %s %lu ms (c3d_fini %s, in-flight 0)", rel_ok ? "ok" : "timeout", (unsigned long)ms_since(s_state_t0),
            ra.c3d_fini ? "yes" : "no");
    }
    rec_write();

    args_collect();

    /* E8 SERVICES: audio, jobs, disc, supervisor, devupdate (no GSP use), cpu limit, SD flush, thread report, log */
    state_begin(8, E8_MS);
    rec("E8 services begin");
    rec_write(); /* an exit that dies in here still names the stage below next boot */
    s_services_stage = "-";
    plat_axi_exit(); /* switch axiprobe: the final summary */
    plat_a9l_exit(); /* ARM9 channel: the magic is zeroed first (bounded, no I/O), the ARM9 stops watching */
    plat_log_exit_quiesce(); /* the two jobs below log from two threads: no log call may block on the card or socket stop */
    Thread t_svc, t_du;
    Job* j_du = job_start(job_devupdate, NULL, 32 * 1024, &t_du); /* two helpers at once: one bound for both */
    Job* j_svc = job_start(job_services, NULL, 32 * 1024, &t_svc);
    while ((!__atomic_load_n(&j_svc->done, __ATOMIC_ACQUIRE) || !__atomic_load_n(&j_du->done, __ATOMIC_ACQUIRE)) &&
           ms_since(s_state_t0) < E8_MS) {
        svcSleepThread(1000000LL);
    }
    int du_ok = __atomic_load_n(&j_du->done, __ATOMIC_ACQUIRE);
    int svc_ok = __atomic_load_n(&j_svc->done, __ATOMIC_ACQUIRE);
    job_reap(j_du, t_du);
    job_reap(j_svc, t_svc);
    if (svc_ok && du_ok) {
        rec("E8 services ok %lu ms", (unsigned long)ms_since(s_state_t0));
    } else {
        to_recovery();
        rec("E8 services timeout %u ms:%s%s%s%s%s", (unsigned)E8_MS, du_ok ? "" : " devupdate_stop in \"",
            du_ok ? "" : devupdate_stop_stage(), du_ok ? "" : "\";", svc_ok ? "" : " other services in \"",
            svc_ok ? "" : (const char*)s_services_stage);
        rec_write();
    }

    /* E9 FINAL: the chainloader and its args (here and only here), aptExit (bounded), then the process ends */
    state_begin(9, E9_PREP_MS);
    int reboot = s_req.reason == PLAT_EXIT_DEVUPDATE_REBOOT || s_ns_reroute;
    int prep_ok = run_bounded(job_prepare, NULL, E9_PREP_MS, 32 * 1024);
    if (!prep_ok) {
        rec("E9 prepare no answer %u ms in step \"%s\"", (unsigned)E9_PREP_MS, (const char*)s_prep_stage);
    }
    const char* what = s_ns_reroute ? "NS-started process: relaunch by NS_RebootToTitle (no chainload)" : reboot ? "reboot own title" : s_req.target == PLAT_EXIT_T_SELF ? "chainload self" :
                       s_req.target == PLAT_EXIT_T_DEVUPDATE ? "chainload devupdate target" :
                       s_req.target == PLAT_EXIT_T_TITLE ? "chainload title" : "home";
    rec("E9 %s%s (args %lu bytes) %s", what, prep_ok ? "" : " (prepare timed out)", (unsigned long)(s_req.target == PLAT_EXIT_T_TITLE ? 0 : devupdate_next_args_len()),
        s_req.target == PLAT_EXIT_T_TITLE ? "title" : "");
    rec("total %lu ms%s", (unsigned long)ms_since(s_t0), s_flavour == PLAT_EXIT_RECOVERY ? " (recovery)" : "");
    rec_write();
    final_exit(reboot);
}

static void plat_exit_run(void) {
    if (__atomic_exchange_n(&s_running, 1, __ATOMIC_ACQ_REL)) {
        for (;;) {
            svcSleepThread(1000000000LL);
        }
    }
    run_states();
    end_process("run");
}

/* The system asked the app to close (power off from the HOME Menu's power dialog, an order to close). libctru's APT
 * event thread sets the flag at once, but only the game thread's aptMainLoop acts on it, and while the app is away that
 * thread waits inside aptMainLoop for a parameter from the HOME Menu. A power-off may never send one: the process then
 * stays up, with every thread running, until the system ends it (console crash, build #1359). So the controller, which
 * is awake every 100 ms anyway, asks for the exit itself when the flag has stood for APT_CLOSE_GRACE_MS and the game
 * thread has not asked. An answering game thread (the normal case: a frame or a wake) always wins this race.
 * Reason POWER_OFF: "the system closed us and the game thread did not answer". */
#define APT_CLOSE_GRACE_MS 300u
static void watch_apt_close(void) {
    static u64 s_seen;
    if (!aptShouldClose()) {
        s_seen = 0;
        return;
    }
    if (s_seen == 0) {
        s_seen = tick();
        PLOG_I("apt: the system asked the app to close (active %d, jump-to-home %d, gpu %s); the game thread has %u ms to answer",
               (int)aptIsActive(), (int)aptShouldJumpToHome(), gpuown_name(gpuown_state()), (unsigned)APT_CLOSE_GRACE_MS);
        snprintf(s_pre, sizeof(s_pre), "A0 close request seen at uptime %lu ms (active %d, jump-to-home %d, gpu %s)",
                 (unsigned long)plat_uptime_ms(), (int)aptIsActive(), (int)aptShouldJumpToHome(), gpuown_name(gpuown_state()));
        s_rec_n = 0;
        s_rec[0] = '\0';
        rec("%s", s_pre);
        rec_write(); /* flushes the live log first, then the card: the console may power off next */
        return;
    }
    if (ms_since(s_seen) >= APT_CLOSE_GRACE_MS) {
        PLOG_W("apt: close request not answered by the game thread in %u ms (it is away or blocked): exit POWER_OFF",
               (unsigned)APT_CLOSE_GRACE_MS);
        plat_exit_request(PLAT_EXIT_POWER_OFF, PLAT_EXIT_HAPPY, PLAT_EXIT_T_NONE, 0, NULL);
    }
}

static void ctl_main(void* arg) {
    (void)arg;
    plat_thread_register("exitctl", 32 * 1024);
    __atomic_store_n(&s_ctl_ready, 1, __ATOMIC_RELEASE);
    for (;;) {
        /* A lost signal costs 100 ms, not a hang: the word is polled too. */
        LightEvent_WaitTimeout(&s_ev, 100000000LL);
        if (__atomic_load_n(&s_word, __ATOMIC_ACQUIRE) == REQ_NONE) {
            watch_apt_close();
        }
        if (__atomic_load_n(&s_word, __ATOMIC_ACQUIRE) == REQ_READY) {
            plat_exit_run();
        }
    }
}

/* Started once, early, after the crash handler and the log exist. */
void plat_exit_start(void) {
    plat_exit_init();
    if (s_ctl_thread != NULL) {
        return;
    }
    s_ctl_thread = threadCreate(ctl_main, NULL, 32 * 1024, 0x18, 0, false);
    if (s_ctl_thread == NULL) {
        PLOG_E("exit: no controller thread: exits run on the requesting thread");
    }
}

/* The last resort (the crash library's guard: the controller did not reach E9 in HARD_BOUND_MS + 3 s). The same
 * guarded and bounded GPU steps, then aptExit and the end; never a bare svcExitProcess. */
void plat_exit_terminal(const char* what) {
    if (__atomic_exchange_n(&s_terminal, 1, __ATOMIC_ACQ_REL)) {
        return;
    }
    plat_a9hb_exit(); /* switch a9hb: the exit ends here at the latest: the clean-exit value 1 */
    plat_exit_sd_suspect(); /* the controller is stuck: the card may be why; the record goes through a bounded helper */
    rec("TERMINAL: guard \"%s\" fired in state E%lu after %lu ms", what != NULL ? what : "?",
        (unsigned long)__atomic_load_n(&s_state_no, __ATOMIC_ACQUIRE), (unsigned long)ms_since(s_t0));
    rec_write();
    exitgpu_close();
    if (gpuown_can_reset() && !__atomic_exchange_n(&s_reset_started, 1, __ATOMIC_ACQ_REL)) {
        Result rc = (Result)0xFFFFFFFFu;
        run_bounded(job_reset, &rc, 300, 16 * 1024);
    }
    if (!__atomic_exchange_n(&s_release_started, 1, __ATOMIC_ACQ_REL)) {
        ReleaseArg ra = {0};
        run_bounded(job_release, &ra, 300, 32 * 1024);
    }
    rec("TERMINAL: aptExit, then the process ends");
    rec_write();
    final_exit(0);
}

/* ---- Test switch (Debug mode): exittest=KIND:FRAME ----
 * At game frame FRAME the game thread asks for an exit the way a game path does: home (an APT exit: the user closed to
 * HOME or powered off; HAPPY), reboot (Reboot Game, OSResetSystem: RESTART, self), relaunch (the Options relaunch with
 * the current switches: RESTART, self with args), tool (the dev modes' end). Once per boot; the exit stress test
 * (tools/port3ds/exit_stress.py) drives it. */
void plat_exit_test_frame(uint32_t frame) {
    static int s_parsed, s_frame = -1, s_kind;
    if (!s_parsed) {
        s_parsed = 1;
        char v[32];
        if (plat_debug() && plat_switch_value("exittest", v, sizeof(v))) {
            char* c = strchr(v, ':');
            s_frame = c != NULL ? atoi(c + 1) : 1;
            if (c != NULL) {
                *c = '\0';
            }
            s_kind = strcmp(v, "home") == 0 ? 1 : strcmp(v, "reboot") == 0 ? 2 : strcmp(v, "relaunch") == 0 ? 3 : 0;
            if (s_kind == 0) {
                s_frame = -1;
                PLOG_W("exittest=%s: not understood (home, reboot or relaunch, then :FRAME)", v);
            }
        }
    }
    if (s_frame < 0 || (int)frame < s_frame) {
        return;
    }
    s_frame = -1;
    PLOG_W("exittest: %s at game frame %lu", s_kind == 1 ? "home" : s_kind == 2 ? "reboot" : "relaunch", (unsigned long)frame);
    switch (s_kind) {
    case 1: plat_exit_now(PLAT_EXIT_TEST, PLAT_EXIT_HAPPY, PLAT_EXIT_T_NONE, 0, NULL); break;
    case 2: plat_exit_now(PLAT_EXIT_REBOOT_GAME, PLAT_EXIT_RESTART, PLAT_EXIT_T_SELF, 0, NULL); break;
    default: plat_exit_now(PLAT_EXIT_OPTIONS_RELAUNCH, PLAT_EXIT_RESTART, PLAT_EXIT_T_SELF, 0, plat_switches_text()); break;
    }
}

/* ---- Glue for the other modules ---- */

/* The crash library's requests (plat/crash.c wires them). */
static PlatExitReason hang_reason(int why) {
    switch (why) {
    case CRASH_EXIT_HANG_SLOW: return PLAT_EXIT_HANG_SLOW;
    case CRASH_EXIT_HANG_BOOT: return PLAT_EXIT_HANG_BOOT;
    case CRASH_EXIT_APP_HANG + 1: return PLAT_EXIT_HANG_LOG;
    default: return PLAT_EXIT_HANG_FRAME;
    }
}

/* A detected hang ends like this, always: a restart flavour (the GPU reset is decided by E5 alone; timeouts raise the flavour) and, with the updater on, a
 * relaunch of the title with plain arguments (the test switches of the run that hung are not replayed); else HOME. */
static void hang_exit(PlatExitReason reason) {
    if (reason == PLAT_EXIT_HANG_LOG) {
        plat_exit_sd_suspect();
    }
    if (plat_devupdate_enabled()) {
        devupdate_set_next_args("");
        plat_exit_request(reason, PLAT_EXIT_RESTART, PLAT_EXIT_T_DEVUPDATE, 0, NULL);
    } else {
        plat_exit_request(reason, PLAT_EXIT_RESTART, PLAT_EXIT_T_NONE, 0, NULL);
    }
}

/* The app's own detectors (the GPU fence wait): the same path as the library's hang reports, without a report. */
void plat_exit_hang(PlatExitReason reason) { hang_exit(reason); }

void plat_exit_from_crash(int why) {
    if (why >= CRASH_EXIT_APP_HANG || why == CRASH_EXIT_HANG || why == CRASH_EXIT_HANG_SLOW || why == CRASH_EXIT_HANG_BOOT ||
        why == CRASH_EXIT_RECOVERY_TIMEOUT) {
        hang_exit(why == CRASH_EXIT_RECOVERY_TIMEOUT ? PLAT_EXIT_HANG_RECOVERY : hang_reason(why));
        return;
    }
    switch (why) {
    case CRASH_EXIT_RECOVERY: plat_exit_request(PLAT_EXIT_RECOVERY_EXIT, PLAT_EXIT_RECOVERY, PLAT_EXIT_T_NONE, 0, NULL); break;
    case CRASH_EXIT_RECOVERY_CHAINLOAD:
        plat_exit_request(PLAT_EXIT_RECOVERY_EXIT, PLAT_EXIT_RECOVERY, PLAT_EXIT_T_DEVUPDATE, 0, NULL);
        break;
    case CRASH_EXIT_WATCHDOG: plat_exit_request(PLAT_EXIT_WATCHDOG, PLAT_EXIT_RECOVERY, PLAT_EXIT_T_NONE, 0, NULL); break;
    case CRASH_EXIT_START: plat_exit_request(PLAT_EXIT_CRASH, PLAT_EXIT_RECOVERY, PLAT_EXIT_T_NONE, 0, NULL); break;
    default: plat_exit_request(PLAT_EXIT_CRASH, PLAT_EXIT_RECOVERY, PLAT_EXIT_T_NONE, 0, NULL); break;
    }
}

/* A boot error (no disc, wrong console, no memory): the message on the top screen until START, then a happy exit.
 * The GPU of the game is taken down first when it runs (message screens cover errors after plat_gpu_init too). */
void plat_exit_boot_screen(const char* text, void (*gpu_shutdown)(void)) {
    if (gpu_shutdown != NULL) {
        gpu_shutdown(); /* citro3d and gfx down, so the console can take the screen */
    }
    plat_vblank_stop();
    gfxInitDefault();
    s_extra_gfx = 1;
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
    plat_exit_now(PLAT_EXIT_BOOT_ERROR, PLAT_EXIT_HAPPY, PLAT_EXIT_T_NONE, 0, NULL);
}
