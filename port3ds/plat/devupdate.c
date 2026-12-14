/* TTYD's glue to the ctr-devkit updater (libs/ctr-devkit/devupdate/).
 * Part of Debug mode (plat.h plat_debug): off when Debug mode is off (no thread, no soc buffer), on when it is on
 * unless the switch nodevupdate is given or the option "devupdate" (Select menu, options.txt) is off.
 *
 *   devupdate             start the server at boot (TCP 5050)
 *   devupdateport=N       another port
 *   devupdatetoken=TEXT   a shared secret the PC tool must send
 *
 * From the PC: libs/ctr-devkit/devupdate/devupdate.py push|restart|ping|report.
 *   - on_begin (a push or restart starts) pauses the game thread at the next
 *     frame boundary (plat_frame_poll), with the GPU idle, mutes the DSP,
 *     lowers the core 1 limit to 30% (the network has more of core 1) and
 *     holds the watchdog;
 *   - on_ready waits for a save write in progress (see below);
 *   - on_relaunch wakes the game thread, which the exit controller handles (plat/exitctl.c):
 *     the normal exit, whose aptExit starts the new build with the switches
 *     as APT deliver arguments (plat_switches_load reads them);
 *   - on_resume undoes on_begin when there is no relaunch;
 *   - the updater screen (updater_redraw): the library's step list (devupdate_progress, devupdate_format) on
 *     the whole bottom screen, drawn by the CPU (plat_updater_lines in plat/menu.c, ctrdk fbtext); on_begin,
 *     on_ready add the game's own steps (pause, audio, save write);
 *   - a crash hands over to the updater's recovery mode (plat/crash.c) first thing, before the report's
 *     slow steps; the recovery thread is registered as essential with the crash handler (on_thread) and
 *     waits for the network without a limit; its requests show the same view, CPU-drawn, no GPU;
 *   - queue runs (devupdate.py queue ...): the library's files and queue
 *     commands keep their files in sdmc:/3ds/ttyd/queue/ and write the card
 *     through plat/sdio.c; each log line goes to the queue's `until` matcher
 *     and each game frame is counted. See docs/PORT_3DS_TESTING.md, "Console walk".
 */
#include <arpa/inet.h>
#include <stdio.h>
#include <netinet/in.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "ctrdk/crash.h"
#include "ctrdk/devupdate.h"
#include "plat/audio.h"
#include "plat/gpu.h"
#include "plat/options.h"
#include "options_internal.h"
#include "plat_internal.h"
#include "port3ds_build.h"

static volatile int s_pause_req, s_paused, s_relaunch;
static LightEvent s_resume;
static int (*s_save_busy)(void);
static char s_token[32];
static volatile int s_update_failed;
static char s_build_line[64];
#define PAUSE_WAIT_MS 2000 /* the longest on_begin waits for the game thread's next frame boundary */

void plat_set_save_busy(int (*fn)(void)) { s_save_busy = fn; }
int plat_save_busy(void) { return s_save_busy != NULL && s_save_busy(); }
/* Debug mode off (plat.h plat_debug): never (no thread, no soc buffer), unless the test escape
 * retailkeep=devupdate names it. Debug mode on: on unless the switch nodevupdate is given or the option is off;
 * a devupdate relaunch (which keeps the server on even when the restart gave no switches) or the switch
 * devupdate turn it on over the option. */
int plat_devupdate_enabled(void) {
    static int s_enabled = -1; /* decided once, at boot (the option is read from options.txt then) */
    if (s_enabled >= 0) {
        return s_enabled;
    }
    int opt = plat_opt_get(PLAT_OPT_KEY_DEVUPDATE, -1); /* -1: the player never set it */
    if (plat_retail() && !plat_retail_keeps("devupdate")) {
        s_enabled = 0; /* Debug mode off: nothing in the background */
    } else if (devupdate_launched() || plat_switch_has("devupdate") || opt == 1) {
        s_enabled = 1;
    } else {
        s_enabled = !plat_retail() && !plat_switch_has("nodevupdate") && opt != 0;
    }
    return s_enabled;
}

/* The option's value as the Select menu shows it: what the next launch will do (Debug mode on). */
int plat_devupdate_wanted(void) {
    if (!plat_debug_wanted()) {
        return 0;
    }
    int opt = plat_opt_get(PLAT_OPT_KEY_DEVUPDATE, -1);
    if (opt >= 0) {
        return opt;
    }
    return !plat_switch_has("nodevupdate");
}

/* "192.168.1.20:5050" while the server runs and the console has an address, else "". */
void plat_devupdate_address(char* out, size_t n) {
    out[0] = '\0';
    if (!devupdate_running()) {
        return;
    }
    unsigned long ip = (uint32_t)gethostid(); /* libctru's soc: the console's address, network byte order */
    if (ip == 0 || ip == 0x0100007f) {
        return;
    }
    snprintf(out, n, "%lu.%lu.%lu.%lu:%d", ip & 255, (ip >> 8) & 255, (ip >> 16) & 255, ip >> 24,
             plat_switch_int("devupdateport", DEVUPDATE_DEFAULT_PORT));
}

/* Restart the title now with the current switches (the way a devupdate restart does), so a
 * changed option or the server takes effect at once. */
void plat_relaunch(void) {
    PLOG_I("relaunch requested, args \"%s\"", plat_switches_text());
    plat_options_save();
    plat_exit_now(PLAT_EXIT_OPTIONS_RELAUNCH, PLAT_EXIT_RESTART, PLAT_EXIT_T_SELF, 0, plat_switches_text());
}

int plat_devupdate_game_paused(void) { return s_paused; }

/* The files and queue commands write the card through plat/sdio.c (core 1), like every other writer. */
static int st_write(const char* path, uint64_t off, const void* data, size_t n, void* user) {
    (void)user;
    return off == 0 ? plat_sd_write_file(path, data, n, 0) : plat_sd_write_at(path, off, data, n);
}
static int st_append(const char* path, const void* data, size_t n, void* user) {
    (void)user;
    return plat_sd_append(path, data, n);
}
static int st_rename(const char* from, const char* to, void* user) {
    (void)user;
    plat_sd_remove(to); /* the queue runs in order: the remove is done before the rename */
    return plat_sd_rename(from, to);
}
static int st_remove(const char* path, void* user) {
    (void)user;
    return plat_sd_remove(path);
}
static int st_mkdir(const char* path, void* user) {
    (void)user;
    return plat_sd_mkdir(path);
}
static void st_flush(void* user) {
    (void)user;
    plat_sd_flush();
}
static void* st_read(const char* path, size_t* n, void* user) {
    (void)user;
    return plat_sd_read_file(path, n);
}
static const DevUpdateStore s_store = {st_write, st_append, st_rename, st_remove, st_mkdir, st_flush, st_read};

/* The decision of on_begin, kept for on_resume: the GPU state must not change between the two halves of a pause. */
static int s_pause_nogpu;

/* Game thread, once per frame (plat_frame_poll): the pause point. */
void plat_devupdate_frame(void) {
    devupdate_queue_frame(); /* a queue entry's frame count (a plain return when no queue runs) */
    if (!s_pause_req) {
        return;
    }
    if (!plat_no_game_gpu()) { /* probe and calib modes: no game GPU, no render thread to sync (render_record would overflow the command buffer) */
        plat_gpu_sync(); /* the render thread has run everything this frame recorded */
    }
    s_paused = 1;
    PLOG_I("devupdate: game thread paused at frame %lu", (unsigned long)plat_wd_frames());
    /* Bounded: a PC that dies in the middle of a transfer must not leave the game paused for good. The longest
     * legitimate update (a CIA over WLAN, the install, the relaunch) is far below 4 min. */
    int resumed = 0;
    const uint32_t own0 = plat_owned_ms(); /* owned time: HOME and sleep during the pause do not count (H8) */
    while (!resumed && plat_owned_ms() - own0 < 240000u) {
        resumed = LightEvent_WaitTimeout(&s_resume, 500000000LL) == 0;
    }
    if (!resumed) {
        PLOG_W("devupdate: no resume or relaunch in 240 s: the game thread goes on");
        s_pause_req = 0;
    }
    s_paused = 0;
    if (plat_exit_active()) {
        /* The exit controller runs (a restart, a push, an exit by another thread): this thread is stopped for good,
         * after its GPU work was synced above. It does not run any exit step itself. */
        PLOG_I("devupdate: the exit controller has the process; the game thread stops");
        plat_exit_park_self();
    }
    PLOG_I("devupdate: game thread resumed");
}

/* The updater screen: the library's progress model as text (devupdate_format), drawn by the CPU on the whole
 * bottom screen (plat_updater_lines). In recovery mode the same view replaces the crash screen's bottom half
 * once the PC sends a request; nothing there touches the GPU, GSP or the console lock. */
static char s_footer[48];
static uint32_t s_footer_req = 0xFFFFFFFFu;

static void updater_redraw(void) {
    const DevUpdateProgress* p = devupdate_progress();
    int recovery = devupdate_in_recovery();
    if (recovery && (p->request == DEVUPDATE_REQ_RECOVERY || p->request == DEVUPDATE_REQ_NONE)) {
        return; /* recovery mode starting: the crash screen keeps the bottom until the PC sends a request */
    }
    uint32_t req_key = (uint32_t)p->request << 1 | (uint32_t)recovery;
    if (req_key != s_footer_req || s_footer[0] == '\0') {
        char addr[24];
        plat_devupdate_address(addr, sizeof(addr)); /* a soc call: once per request, not per redraw */
        snprintf(s_footer, sizeof(s_footer), "%s", addr[0] ? addr : "(no network address)");
        s_footer_req = req_key;
    }
    static char lines[30 * 41];
    static uint8_t kinds[30];
    char foot[48];
    plat_footer_text(foot, (int)sizeof(foot), s_footer); /* the server address and the uptime at the bottom right */
    DevUpdateFormatInfo info = {"TTYD 3DS updater", s_build_line, foot};
    devupdate_format(p, &info, lines, kinds, 40, 30);
    plat_updater_lines(lines, kinds, 30, recovery);
}

static void on_begin(void* user) {
    (void)user;
    PLOG_I("devupdate: build %s -> %s", s_build_line,
           devupdate_incoming_version()[0] ? devupdate_incoming_version() : "?");
    plat_updater_screen(1); /* the whole bottom screen: cleared, the log and the HUD go to their buffers */
    updater_redraw();
    s_relaunch = 0;
    LightEvent_Clear(&s_resume);
    devupdate_step_begin("pause game");
    s_pause_req = 1;
    /* No state of the game may block an update: wait at most PAUSE_WAIT_MS for the game thread to reach
     * a frame boundary (the Options menu polls every 16 ms; a map load, a battle start or a card write
     * may take longer). Past that the update goes on with the thread still running; it holds at its
     * next frame boundary (s_pause_req stays set), and a relaunch ends the process even if it never gets
     * there (the library's relaunch deadline). What the thread was in is logged. */
    int waited = 0;
    while (waited < PAUSE_WAIT_MS && !s_paused) {
        svcSleepThread(10000000LL);
        waited += 10;
    }
    devupdate_step_end(true, s_paused ? "at frame boundary" : "still running");
    if (!s_paused) {
        PLOG_W("devupdate: the game thread did not reach a frame boundary in %d ms; going on (phase \"%s\", map %s, "
               "options menu %d, save busy %d, stereo %d, wd holds %d, frame %lu)",
               waited, plat_get_phase(), plat_get_map_name(), plat_options_menu_is_open(),
               s_save_busy != NULL ? s_save_busy() : 0, (int)gfxIs3D(), crash_wd_held(),
               (unsigned long)plat_wd_frames());
    } else if (waited > 0) {
        PLOG_I("devupdate: the game thread paused after %d ms (phase \"%s\", options menu %d, save busy %d)", waited,
               plat_get_phase(), plat_options_menu_is_open(), s_save_busy != NULL ? s_save_busy() : 0);
    }
    s_pause_nogpu = plat_no_game_gpu();
    if (s_pause_nogpu) {
        devupdate_step_begin("hold watchdog (probe mode)");
        plat_wd_hold(1); /* probe mode: no game, no audio, no GPU of the game to grey */
    } else {
        devupdate_step_begin("mute audio, hold watchdog");
        plat_pause_begin_updater(s_paused); /* the shared debug pause: watchdog held (no frames is not a hang), sound muted, top screen greyed (only with the game thread parked: the GPU is idle then) */
    }
    devupdate_step_end(true, s_paused && !s_pause_nogpu ? "greyed" : NULL);
    devupdate_step_begin("core 1 limit");
    plat_cpu_limit_transfer(1);
    devupdate_step_end(true, "30%");
}

static void on_status(DevUpdatePhase phase, uint32_t done, uint32_t total, const char* text, void* user) {
    (void)user;
    (void)done;
    (void)total;
    (void)text;
    if (phase == DEVUPDATE_PH_ERROR) {
        s_update_failed = 1;
    }
    updater_redraw();
}

static void on_resume(void* user) {
    (void)user;
    if (devupdate_in_recovery()) {
        /* A crash came during this request: the crash screen and the recovery view own the screens now, and the
         * game, audio and the watchdog are the crash handler's. Only the paused game thread is let go. */
        s_pause_req = 0;
        LightEvent_Signal(&s_resume);
        return;
    }
    if (s_update_failed) {
        for (int i = 0; i < 10; i++) {
            svcSleepThread(300000000LL); /* the error stays readable before the old screen returns */
            plat_menu_shot_tick();
        }
        s_update_failed = 0;
    }
    plat_updater_screen(0);
    plat_cpu_limit_transfer(0);
    s_pause_req = 0;
    LightEvent_Signal(&s_resume);
    if (s_pause_nogpu) {
        plat_wd_hold(0);
    } else {
        plat_pause_end(); /* un-grey, un-mute, release the watchdog, count the pause */
    }
}

/* Before a relaunch. This only waits for a save write in progress to finish:
 * the card layer (port3ds/game/card.c) opens, writes, fsyncs and closes each
 * card file per operation, so once its queue is empty no card file is open.
 * It never deletes, truncates, reformats or recreates save files, and the
 * CIA install leaves sdmc:/3ds/ttyd/ (card/ and everything else) untouched. */
static bool on_ready(void* user) {
    (void)user;
    /* Only the card queue matters here. The watchdog hold count is not looked at: the Options menu,
     * a load and the pause itself all hold it, and none of them is a reason to delay the relaunch. */
    int waited = 0;
    int busy = s_save_busy != NULL && s_save_busy();
    if (busy) {
        devupdate_step_begin("wait for the save write");
    }
    while (s_save_busy != NULL && s_save_busy() && waited < 1000) {
        svcSleepThread(10000000LL); /* up to 10 s */
        waited++;
    }
    if (busy) {
        devupdate_step_end(waited < 1000, waited < 1000 ? "written" : "still busy");
    }
    if (waited >= 1000) {
        PLOG_W("devupdate: a save was still running after 10 s; relaunching anyway");
    } else if (waited > 0) {
        PLOG_I("devupdate: waited %d ms for a save to finish", waited * 10);
    }
    return true;
}

static void on_relaunch(void* user) {
    (void)user;
    s_relaunch = 1;
    s_pause_req = 1; /* a game thread that has not paused yet stops at its next frame */
    crash_wd_hold(false);
    /* The one exit controller does the rest (docs/archive/PORT_3DS_EXIT_ROOTCAUSE.md): no deadline here, no crash guard, no
     * wake of the game thread to run plat_quit. The title and arguments are the library's next target. */
    plat_exit_request(PLAT_EXIT_DEVUPDATE_RESTART, PLAT_EXIT_RESTART, PLAT_EXIT_T_DEVUPDATE, 0, NULL);
}

/* The "reboot" command and the recovery view's exits: requests, never an end on the server thread. */
static void on_exit_request(int kind, bool relaunch, void* user) {
    (void)user;
    (void)relaunch;
    if (kind == DEVUPDATE_EXIT_REBOOT) {
        if (plat_gpu_hung()) {
            /* A proven-dead GPU: the one case the console reboot (NS_RebootToTitle, then the hardware reset) is for. */
            plat_exit_request(PLAT_EXIT_DEVUPDATE_REBOOT, PLAT_EXIT_RECOVERY, PLAT_EXIT_T_NONE, 0, NULL);
        } else {
            /* A healthy GPU: the same bounded exit as every other restart (no forced GPU reset, GPU released, then the
             * title starts itself again). The console reboot twice stopped a console with a healthy game running. */
            plat_exit_request(PLAT_EXIT_REBOOT_CMD, PLAT_EXIT_RESTART, PLAT_EXIT_T_SELF, 0, NULL);
        }
    }
}

static void on_recovery_exit(bool relaunch, void* user) {
    (void)user;
    crash_recovery_exit(relaunch);
}

/* The "reboot" command (dev recovery from a dead GPU), on the server thread: nothing here touches the GPU. The log is
 * written to the card in this thread first (the crash path's flush: the log writer stays off afterwards, which is
 * fine as the console reboots; if the reboot fails the rest of this run is not logged to the card). */
static int on_reboot(void* user) {
    (void)user;
    if (!plat_gpu_hung()) {
        PLOG_W("devupdate: reboot command: the GPU answers, so the bounded exit and a relaunch (no console reboot)");
        return 0; /* the log writer stays on: the exit controller writes its record and stops it */
    }
    PLOG_W("devupdate: reboot command: GPU hung: flushing the log, then NS_RebootToTitle");
    plat_log_crash_flush();
    return 0;
}

static void log_line(int level, const char* text, void* user) {
    (void)user;
    plat_log(level, "%s", text);
}

/* The library's server and recovery threads: registered with the crash handler (stack scan, thread table);
 * the recovery thread is the one a crash in recovery mode must not lose. */
static void on_thread(const char* name, void* user) {
    (void)user;
    plat_threadreg_name_self(name);
    crash_thread_register(name, 0x6000);
    if (strcmp(name, "du-recovery") == 0) {
        crash_thread_essential();
    }
}

static bool recovery_hook(const char* report, void* user) {
    (void)user;
    return devupdate_enter_recovery(report);
}

/* ---- live switch changes (the "set" command) ----
 * on_set runs on the update server thread: it asks the game's allow-list and queues the change in a ring; the game
 * thread takes the entries at its frame boundary (plat_live_poll). One producer (the server handles one request at
 * a time), one consumer. */
#define LIVE_RING 8
typedef struct {
    char key[32];
    char value[32];
} LiveEntry;
static LiveEntry s_live_ring[LIVE_RING];
static volatile uint32_t s_live_head, s_live_tail; /* head: written by the server thread, tail: by the game thread */
static PlatLiveAllow s_live_allow;
static PlatLiveApply s_live_apply;
volatile int plat_live_queued;

void plat_live_register(PlatLiveAllow allow, PlatLiveApply apply) {
    s_live_allow = allow;
    s_live_apply = apply;
}

static int on_set(const char* key, const char* value, char* reply, size_t reply_n, void* user) {
    (void)user;
    if (s_live_allow == NULL || s_live_apply == NULL || strlen(key) >= sizeof(s_live_ring[0].key) ||
        strlen(value) >= sizeof(s_live_ring[0].value)) {
        PLOG_W("live: %s not live-safe", key);
        snprintf(reply, reply_n, "%s not live-safe (no live changes registered or text too long)", key);
        return 1;
    }
    char why[64];
    why[0] = '\0';
    if (!s_live_allow(key, value, why, sizeof(why))) {
        PLOG_W("live: %s not live-safe", key);
        snprintf(reply, reply_n, "%s not live-safe%s%s", key, why[0] != '\0' ? ": " : "", why);
        return 1;
    }
    uint32_t head = s_live_head;
    if (head - s_live_tail >= LIVE_RING) {
        snprintf(reply, reply_n, "%s: the game has not taken the earlier changes yet", key);
        return 2;
    }
    LiveEntry* e = &s_live_ring[head % LIVE_RING];
    snprintf(e->key, sizeof(e->key), "%s", key);
    snprintf(e->value, sizeof(e->value), "%s", value);
    __atomic_store_n(&s_live_head, head + 1, __ATOMIC_RELEASE);
    plat_live_queued = 1;
    snprintf(reply, reply_n, "%s=%s queued for the next frame", key, value);
    return 0;
}

void plat_live_run(void) {
    plat_live_queued = 0;
    while (s_live_tail != __atomic_load_n(&s_live_head, __ATOMIC_ACQUIRE)) {
        LiveEntry e = s_live_ring[s_live_tail % LIVE_RING];
        __atomic_store_n(&s_live_tail, s_live_tail + 1, __ATOMIC_RELEASE);
        if (s_live_apply != NULL) {
            s_live_apply(e.key, e.value);
        }
    }
}

PlatRecoveryHook plat_devupdate_recovery_hook(void) { return plat_devupdate_enabled() ? recovery_hook : NULL; }

void plat_devupdate_init(void) {
    if (!plat_devupdate_enabled()) {
        return;
    }
    LightEvent_Init(&s_resume, RESET_ONESHOT);
    snprintf(s_build_line, sizeof(s_build_line), "%s", plat_build_string()); /* also for the recovery view */
    if (devupdate_launch_from()[0] != '\0') {
        PLOG_I("updated from %s", devupdate_launch_from());
    }
    PLOG_I("devupdate: launch args \"%s\"%s", devupdate_launch_args(),
           devupdate_launched() ? " (relaunched by devupdate)" : "");
    {
        int32_t rc = 0;
        bool got = false, pre = false;
        devupdate_launch_args_diag(&rc, &got, &pre);
        uint64_t snd = 0;
        const uint8_t* hd = devupdate_launch_args_head(&snd);
        char hx[40];
        for (int i = 0; i < 16; i++) {
            snprintf(hx + 2 * i, 3, "%02x", hd[i]);
        }
        PLOG_I("devupdate: deliver arg: rc %08lx received %d prefix %d head %s sender %016llx", (unsigned long)rc, got ? 1 : 0,
               pre ? 1 : 0, hx, (unsigned long long)snd);
        int fst = -1;
        long fage = 0;
        devupdate_launch_args_file(&fst, &fage);
        PLOG_I("devupdate: args file: state %d age %ld s (time %ld)", fst, fage, (long)time(NULL));
    }
    DevUpdateConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.port = (uint16_t)plat_switch_int("devupdateport", DEVUPDATE_DEFAULT_PORT);
    if (plat_switch_value("devupdatetoken", s_token, sizeof(s_token))) {
        cfg.token = s_token;
    }
    cfg.version = plat_build_string();
    cfg.log_path = "latest.log";
    cfg.report_path = "crash.txt"; /* the crash module appends its report here (plat/crash.c) */
    cfg.on_begin = on_begin;
    cfg.on_ready = on_ready;
    cfg.on_resume = on_resume;
    cfg.on_relaunch = on_relaunch;
    cfg.on_status = on_status;
    cfg.on_recovery_exit = on_recovery_exit;
    cfg.on_exit_request = on_exit_request; /* the library never sets the chainloader or ends the process itself */
    cfg.on_thread = on_thread;
    cfg.recovery_net_seconds = -1; /* after a crash the server waits for the network as long as it takes (START exits) */
    cfg.log = log_line;
    cfg.files_dir = "queue"; /* sdmc:/3ds/ttyd/queue: uploaded padfiles, queue.txt, results.txt, out/ */
    cfg.files_ro_dir = "sdmc:/3ds/ttyd"; /* read-only over the PC ("files get @/latest.log"): the game's latest.log and previous.log */
    cfg.virtual_read = plat_log_virtual_read; /* latest.log from the RAM log buffer unless it is on the card (logsd) */
    cfg.store = &s_store;
    cfg.on_set = on_set;
    cfg.no_reboot = plat_retail(); /* kit 39d33ec: reboot is on whenever the server runs; a retail build refuses it */
    cfg.on_reboot = on_reboot;
    int32_t rc = devupdate_start(&cfg);
    if (rc != 0) {
        PLOG_E("devupdate: not started (%08lx)", (unsigned long)rc);
    } else if (devupdate_queue_active()) {
        plat_log_set_line_hook(devupdate_queue_log_line); /* the entry's `until` pattern is matched against the log */
    }
}

void plat_devupdate_stop(void) { devupdate_stop(); }
