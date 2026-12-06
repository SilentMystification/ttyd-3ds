/* Platform interface: what the game side of the port (port3ds/game, built
 * with the game's int-sized enums) may call in the platform side
 * (port3ds/plat, built with libctru's short enums).
 *
 * Rule for every header in include/plat/: only fixed-size integers,
 * pointers, and structs of those. No enum-typed struct fields and no libctru
 * or game types, so both enum ABIs see the same layout. */
#ifndef PLAT_PLAT_H
#define PLAT_PLAT_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Logging (plat/log.c) ----
 * Lines go to a RAM log buffer (served to the PC over devupdate), the live log (TCP 17492, with switch
 * livelog or when netloaded) and the bottom screen console; to sdmc:/3ds/ttyd/latest.log only with switch logsd=1
 * or the Debug option "Log to SD card". Producers only copy the format and its raw arguments into a lock-free
 * queue; a writer thread on core 1 formats the text and does the I/O.
 * Every line starts with #<sequence>, so a gap shows dropped lines. */
enum { PLAT_LOG_ERROR = 0, PLAT_LOG_WARN = 1, PLAT_LOG_INFO = 2, PLAT_LOG_DEBUG = 3 };
void plat_log(int level, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void plat_vlog(int level, const char* fmt, va_list ap);
/* The TTYD_RETAIL build (CMake -DTTYD_RETAIL=ON, build.sh --retail) compiles every PLOG_* out: the arguments are
 * type-checked and never evaluated. Other builds call plat_log, which returns at its first compare when the
 * level is off or retail mode is on. */
#ifdef TTYD_RETAIL
#define PLAT_RETAIL_BUILD 1
#define PLAT_LOG_AT(level, ...) (0 ? plat_log(level, __VA_ARGS__) : (void)0)
#else
#define PLAT_RETAIL_BUILD 0
#define PLAT_LOG_AT(level, ...) plat_log(level, __VA_ARGS__)
#endif
#define PLOG_E(...) PLAT_LOG_AT(PLAT_LOG_ERROR, __VA_ARGS__)
#define PLOG_W(...) PLAT_LOG_AT(PLAT_LOG_WARN, __VA_ARGS__)
#define PLOG_I(...) PLAT_LOG_AT(PLAT_LOG_INFO, __VA_ARGS__)
#define PLOG_D(...) PLAT_LOG_AT(PLAT_LOG_DEBUG, __VA_ARGS__)
int plat_log_level(void);
/* One line that is written in every mode and build (the bench switch): through the log when it runs, else
 * appended to latest.log by the SD worker. */
void plat_log_always(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

/* ---- Debug mode (plat/switches.c; docs/PORT_3DS_TESTING.md "Debug mode") ----
 * One master setting for every debug and background facility. Debug mode off ("retail mode", the same thing):
 * no log, no stats, counters, verify modes, dumps or test hooks, no update server, supervisor heartbeat,
 * watchdog or guard thread, the HUD at most fps; only the crash handler stays (no cost until a fault). Decided
 * at boot: switch debug=0/1 (retail=1 is debug=0), else the Options "Debug mode" setting (auto = on in a
 * development build, off in a tagged release); always off in a TTYD_RETAIL build.
 * plat_retail() is true when Debug mode is off. */
extern int plat_retail_on;
static inline int plat_retail(void) { return PLAT_RETAIL_BUILD || plat_retail_on; }
static inline int plat_debug(void) { return !plat_retail(); }
int plat_retail_booted(void); /* 1: this launch booted with Debug mode off */
int plat_debug_wanted(void);  /* what the next launch does (a debug=/retail= switch, else the setting) */
int plat_debug_forced(void);  /* 1: a debug=/retail= switch decides, the setting does not */
void plat_debug_set(int on);  /* the menus: stores Debug mode on/off; see switches.c for what changes at once */
void plat_debug_option_changed(void); /* plat/options.c: the "debugmode" option changed */

/* libm call counter (plat/port_mathcount.c, Debug mode only): game/vi.c calls it once per game frame. */
void plat_mathcount_frame(const char* map);

/* ---- Debug switches (plat/switches.c) ----
 * Words from sdmc:/3ds/ttyd/debug3ds.txt and the 3dslink arguments, for
 * example "map=gor_01 shots wdog=20". plat_switch_has("shots") is true for a
 * whole word; plat_switch_value("map", buf, n) copies the text after "map=". */
int plat_switch_has(const char* word);
int plat_switch_value(const char* key, char* out, size_t n);
int plat_switch_int(const char* key, int fallback);
/* 1 = the SP render path is the default (gxone, gxchunk, gximmfl, nmap, nanim, nspr, gxfifo, nmapfast, npcmemo, hitfast,
 * gxsubmit, gxsplit); 0 only with the internal switch gxpath=d, which brings back the old D path for comparison. A switch
 * of the same name still overrides its own default. */
int plat_path_sp(void);
/* Makes later lookups of `key` read `value` (the text "key=value " goes in front of the switch text; the first match wins).
 * Game thread only; for the live changes below, after the owner of the cached value has been told. */
void plat_switch_override(const char* key, const char* value);

/* ---- Live switch changes (plat/devupdate.c; docs/PORT_3DS_TESTING.md "Live changes") ----
 * The PC tool's `devupdate.py set key=value` reaches the game here, while it runs. The update server thread asks
 * `allow` (any thread: a pure lookup in the game's allow-list; returns 1, or 0 with a reason in why) and queues the
 * change; plat_live_poll(), called once per game frame on the game thread, hands the queued changes to `apply` at
 * that frame boundary. A refused key logs "live: <key> not live-safe". The platform layer knows no keys. Debug mode
 * only (the update server does not run otherwise): the per-frame cost when nothing is queued is one load. */
typedef int (*PlatLiveAllow)(const char* key, const char* value, char* why, size_t why_n);
typedef void (*PlatLiveApply)(const char* key, const char* value);
void plat_live_register(PlatLiveAllow allow, PlatLiveApply apply);
extern volatile int plat_live_queued;
void plat_live_run(void);
static inline void plat_live_poll(void) {
    if (__builtin_expect(plat_live_queued, 0)) {
        plat_live_run();
    }
}

/* ---- Time (plat/boot.c) ---- */
#define PLAT_TICKS_PER_SEC 268111856u /* ARM11 system tick */
uint64_t plat_ticks(void);
/* System ticks the game thread has spent in intentional pauses (menus, an update transfer) since boot:
 * a frame's timing subtracts the change over the frame. */
uint64_t plat_paused_ticks(void);
uint32_t plat_uptime_ms(void);
uint64_t plat_rtc_ms_since_1900(void); /* the console's clock */

/* ---- Heap use without a walk (plat/boot.c) ----
 * arena: the heap memory malloc holds now (in use, free holes, at most 128 KiB of free top). peak_take: the
 * highest arena since the last call, then a new period starts. note: one log line for a large allocation. */
uint32_t plat_heap_size(void);
uint32_t plat_heap_arena(void);
uint32_t plat_heap_peak_take(void);
void plat_heap_note(const char* what, unsigned long bytes);

/* ---- Crash handling and exit (plat/crash.c) ----
 * Every thread the port creates installs the exception handler with
 * plat_crash_install_thread(). A crash, plat_fatal() or a watchdog timeout
 * writes [CRASH] lines (registers, stack scan, last phase, current map,
 * build) to latest.log, crash.txt and the live log, then ends the process,
 * which returns to the HOME Menu or the Homebrew Launcher. */
void plat_crash_install_thread(void);
void plat_fatal(const char* fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
void plat_crash_line(const char* s, int n);
/* A problem the user can fix (no disc image, wrong game, no DSP firmware):
 * shown on screen with the message until START, then the process ends.
 * Also written to the log. */
void plat_user_error(const char* fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
/* A one-line message for the player (plat/menu.c): shown on the bottom screen, on the row above the build row, for
 * two minutes, whatever the Debug mode; also logged. 40 characters fit. */
void plat_notice(const char* text);
/* Context shown in crash reports: a short name of what the game loop is
 * doing and the current map (set by the game side). */
void plat_set_phase(const char* phase);
void plat_set_map_name(const char* map);
/* Watchdog: the game loop calls this once per frame. No call for wdog=N
 * seconds (default 10) while the app is in the foreground is a hang. */
void plat_wd_progress(void);
/* Holds the watchdog while a long legitimate wait runs (saving, loading). */
void plat_wd_hold(int on);
/* The card layer registers whether a card operation is queued or running,
 * so a devupdate relaunch waits for it (plat/devupdate.c). */
void plat_set_save_busy(int (*busy)(void));

/* ---- Frame and exit requests (plat/boot.c) ----
 * Called once per frame by the game side. Runs the APT loop (HOME menu,
 * sleep, power). Returns 0 when the system asked the app to close; the
 * caller then calls plat_shutdown(). */
int plat_frame_poll(void);
void plat_shutdown(void) __attribute__((noreturn));
/* ---- Exit (plat/exitctl.c; docs/PORT_3DS_EXIT_ROOTCAUSE.md) ----
 * ALL exits go through one controller thread: nothing else ends the process, resets the GPU, or calls aptExit,
 * svcExitProcess, exit(), NS_RebootToTitle and the like (tools/port3ds/lint_sanity.py rule "exitprim" fails the build
 * when a file outside the controller does). A path only REQUESTS an exit. The first request wins; a later one can only
 * raise the flavour (HAPPY -> RESTART -> RECOVERY). Any thread, any context, lock-free.
 *   reason:  why (the exit record names it)
 *   flavour: HAPPY (the user closes to HOME, power off, an APT exit, a boot error: the GPU is not reset when it is
 *            idle in time), RESTART (the process starts again or another title: the GPU is reset), RECOVERY (a crash,
 *            fatal, watchdog, a step that timed out: the GPU is reset).
 *   target:  what runs next. T_SELF with args (copied now), T_TITLE with a title ID, T_DEVUPDATE (the title and
 *            arguments the updater library holds), or none (HOME). */
typedef enum {
    PLAT_EXIT_HOME_EXIT,
    PLAT_EXIT_POWER_OFF,
    PLAT_EXIT_APT_EXIT,
    PLAT_EXIT_REBOOT_GAME,
    PLAT_EXIT_OPTIONS_RELAUNCH,
    PLAT_EXIT_CHAINLOAD,
    PLAT_EXIT_DEVUPDATE_RESTART,
    PLAT_EXIT_DEVUPDATE_PUSH,
    PLAT_EXIT_DEVUPDATE_LAUNCH,
    PLAT_EXIT_DEVUPDATE_REBOOT,
    PLAT_EXIT_SUPERVISOR,
    PLAT_EXIT_CRASH,
    PLAT_EXIT_FATAL,
    PLAT_EXIT_WATCHDOG,
    PLAT_EXIT_RECOVERY_EXIT,
    PLAT_EXIT_BOOT_ERROR,
    PLAT_EXIT_TOOL_MODE, /* the gpuprobe and calib dev modes end */
    PLAT_EXIT_TEST,      /* exittest=... (the exit stress test) */
    /* Hang classes: every detected hang ends the same way (report, then the exit controller, then HOME or a
     * devupdate relaunch). Reason names in lastexit.txt start with "HANG". WATCHDOG is "HANG_REPORT". */
    PLAT_EXIT_HANG_FRAME,    /* the game thread makes no frame (deadlock, endless loop, a wait that never ends) */
    PLAT_EXIT_HANG_SLOW,     /* frames move, but fewer than the progress limit in the window */
    PLAT_EXIT_HANG_BOOT,     /* no frame at all since start */
    PLAT_EXIT_HANG_LOG,      /* the log writer has data and makes no progress (card or socket stuck) */
    PLAT_EXIT_HANG_GPU,      /* a GPU or render fence wait that no reset ends */
    PLAT_EXIT_HANG_RECOVERY, /* recovery mode waited its bound with nobody asking for an exit */
    PLAT_EXIT_REBOOT_CMD,    /* the devupdate "reboot" command with a healthy GPU: the bounded exit and a relaunch of self */
    PLAT_EXIT_REASONS
} PlatExitReason;
typedef enum { PLAT_EXIT_HAPPY = 0, PLAT_EXIT_RESTART = 1, PLAT_EXIT_RECOVERY = 2 } PlatExitFlavour;
typedef enum { PLAT_EXIT_T_NONE = 0, PLAT_EXIT_T_SELF, PLAT_EXIT_T_TITLE, PLAT_EXIT_T_DEVUPDATE } PlatExitTarget;
void plat_exit_request(PlatExitReason reason, PlatExitFlavour flavour, PlatExitTarget target, uint64_t title_id,
                       const char* args);
/* The game thread's exit: the request, then this thread parks (it is "stopped": the controller runs every step).
 * No exit work runs on the game thread, so a lock it holds cannot stall the exit. Does not return. */
void plat_exit_now(PlatExitReason reason, PlatExitFlavour flavour, PlatExitTarget target, uint64_t title_id,
                   const char* args) __attribute__((noreturn));
int plat_exit_active(void); /* a request exists: the process is ending */
uint32_t plat_owned_ms(void); /* ms of time in which this process owns the GPU (not HOME, an applet or sleep): the clock of every hang bound */
void plat_exit_mark_game_thread(void); /* the calling thread runs game code: its exit request parks it (the game side calls this at an OS thread's start) */
/* The game side's threads end through this: the exit controller (state E3) calls every registered function (in the
 * order registered). Each function ends and joins the threads of one subsystem; the controller bounds the joins
 * (plat_thread_join_ms clamps to the state's budget). At most 16. Call once per subsystem, when it starts its thread. */
void plat_quit_hook_add(void (*fn)(void));

/* ---- Vertical blank (plat/vblank.c) ----
 * Calls `handler` on a dedicated thread at every top-screen vertical blank
 * (59.83 Hz), standing in for the GameCube's retrace interrupt. */
void plat_vblank_start(void (*handler)(void));
uint32_t plat_vblank_count(void);
/* Blocks (kernel address arbiter, no poll) until the vblank thread has counted past `count` (a value of
 * plat_vblank_count). Returns at once when it already has. Before plat_vblank_start: one gspWaitForVBlank. */
void plat_vblank_wait_past(uint32_t count);
/* Measurement mode (vsync=0): the present does not wait for the last swap to reach the screen. */
void plat_gpu_skip_present_wait(int on);
/* Retrace wake latency (Debug mode, pace line): wakes of a sleeping thread, in us, per window. */
/* The debug pipeline's own cost in one window (plat_log_cost_take, plat/log.c): lines and bytes logged, the us the
 * logging threads spent formatting them, the log writer's wakes and busy us, socket sends and bytes, SD writes, accepts. */
typedef struct {
    uint32_t lines, bytes, format_us, writer_wakes, writer_us, sends, sent_bytes, sd_writes, accepts;
    uint32_t call_time_us;    /* estimate of format_us if every line were formatted on the calling thread (every 8th line is timed) */
    uint32_t deferred;        /* lines whose formatting moved to the writer thread */
    uint32_t call_time_lines; /* lines formatted on the calling thread (a format the writer cannot replay) */
    uint32_t accept_us, accept_max_us, drain_us;                       /* writer: time in accept (total, longest) and in the drain */
    uint32_t probe_on, probe_run_us, probe_gap_us, probe_gap_max_us;    /* switch c1probe=1: core 1 time the probe ran / did not get */
} PlatLogCost;
int plat_log_cost_take(PlatLogCost* c); /* 0 when the cost counters are off */
typedef struct { uint32_t n, late, avg_us, max_us; } PlatWake; /* late: more than 1 ms after the vblank thread's tick */
void plat_vblank_wake_game(uint64_t now);
void plat_vblank_wake_take(PlatWake* game, PlatWake* render);

/* ---- Options menu, Settings tab (plat/menu.c) ---- */
/* "Reboot Game" holds the GameCube reset button until the
 * game has seen it (OSGetResetButtonState). */
int plat_reset_requested(void);

/* ---- System information ---- */
int plat_is_new3ds(void);
const char* plat_build_string(void); /* "#<commits> <hash>" */

/* ---- Memory placement (plat/memplace.c) ----
 * A placement is a named buffer region with a size, an ordered list of memory
 * tiers it may live in, and flags saying who touches it. The platform packs
 * all registrations by priority into the tiers at boot (plat_memplace_init),
 * falls down each placement's tier list, logs the result ("[MEM]") and shows
 * the QTM state on the HUD. See docs/PORT_3DS_PLAN.md section 5.7.
 *
 * How a game registers its own placements (the portable path): the game
 * supplies a manifest function and hands it over before boot packs:
 *
 *     static void game_manifest(void) {
 *         int h = plat_place_register("hitdrv", 256u << 10, 64,
 *                                     PLAT_PREFS(PLAT_TIER_QTM, PLAT_TIER_HEAP), PLAT_PF_CPU_SHARED);
 *         plat_place_priority(h, 10);  // lower packs first; default is registration order
 *     }
 *     plat_place_set_manifest(game_manifest);   // before plat_memplace_init
 *
 * and later takes memory with plat_place_alloc(h, bytes, align) (a bump
 * allocation inside the registered region; NULL when it does not fit or the
 * handle is unknown). Names may contain spaces; in the "place=" switch write
 * them as '_'.
 *
 * Tiers: QTM (2 MiB application part of the New 3DS extra RAM), LINEAR
 * (linear heap: CPU, GPU and DSP reach it), HEAP (ordinary cached FCRAM, CPU
 * only), VRAM (switch gpuplace only: PLAT_PF_GPU_ONLY placements, the CPU
 * cannot write it; it opens after the renderer's fixed targets).
 * Rules: a GPU_READ/GPU_WRITE placement is not put in QTM unless the switch
 * "qtmgpu" says the GPU check passed (unverified on hardware); a DSP
 * placement is never put in QTM. The switch
 * "place=<name>:<tier>[,<name>:<tier>...]" (tier qtm, linear or heap) forces a
 * placement's tier for A/B runs; the rules still apply. A bad name or tier is
 * logged and ignored. */
enum {
    PLAT_TIER_QTM = 0,
    PLAT_TIER_LINEAR,
    PLAT_TIER_HEAP,
    PLAT_TIER_VRAM,
    PLAT_TIER_COUNT,
    PLAT_TIER_NONE = 0xFF /* ends a tier list */
};
enum {
    PLAT_PF_CPU_SHARED = 1, /* several cores touch it every frame */
    PLAT_PF_GPU_READ = 2,
    PLAT_PF_GPU_WRITE = 4,
    PLAT_PF_DSP = 8,
    PLAT_PF_GPU_ONLY = 16 /* the CPU never touches it (GPU writes, transfers): may live in VRAM */
};
/* PLAT_PREFS(PLAT_TIER_QTM, PLAT_TIER_HEAP): an ordered tier list, best first. */
#define PLAT_PREFS(...) ((const uint8_t[]){__VA_ARGS__, PLAT_TIER_NONE})
/* Returns a handle (>= 0), or -1 if the table is full or the arguments are bad.
 * Before boot packs this only records the request; afterwards it places at once. */
int plat_place_register(const char* name, size_t bytes, size_t align, const uint8_t* prefs, unsigned flags);
void plat_place_priority(int handle, int priority); /* before packing; lower packs first */
void plat_place_set_manifest(void (*fn)(void));     /* called by plat_memplace_init before packing */
/* Budgets a placement at boot for an owner that registers it later: the later plat_place_register of the same name
 * (bytes not larger) gets this handle and its tier. Up-front budgeting: a late, large registration cannot take a tier
 * from the placements ranked before it. */
int plat_place_reserve(const char* name, size_t bytes, size_t align, const uint8_t* prefs, unsigned flags);
int plat_place_policy(void);          /* switch gpuplace: the measured tier policy is on */
void plat_place_release(int handle);  /* a VRAM placement gives its memory back (nothing on the GPU reads it any more) */
int plat_place_retry(int handle);     /* a released or unplaced VRAM placement tries VRAM again: 1 placed */
void* plat_place_alloc(int handle, size_t size, size_t align);
/* Compatibility ids: the platform's own placements, registered at init in
 * this order, so an id is also its handle. */
enum {
    PLAT_PLACE_GX_RECORD = 0,  /* GX record buffers, core 0 writes, core 2 reads */
    PLAT_PLACE_LOG,            /* log queue and profiler counters (heap) */
    PLAT_PLACE_GX_INDEX,       /* index arenas of the frame records: CPU writes, GPU reads (linear by default) */
    PLAT_PLACE_COUNT
};
int plat_qtm_available(void);
/* The i-th registered placement (0 <= i < the return value, which is the count): its name, base, budget and
 * tier name. For memory-map dumps and tools; any out pointer may be NULL. */
int plat_place_info(int i, const char** name, void** base, size_t* bytes, const char** tier);

#ifdef __cplusplus
}
#endif

#endif
