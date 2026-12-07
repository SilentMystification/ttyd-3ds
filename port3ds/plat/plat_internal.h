/* Declarations shared inside port3ds/plat only (libctru ABI). */
#ifndef PLAT_INTERNAL_H
#define PLAT_INTERNAL_H

#include <3ds.h>

#include "plat/plat.h"
#include "plat/sdio.h"

/* switches.c */
void plat_switches_load(int argc, char** argv);
const char* plat_switches_text(void);

/* log.c */
void plat_log_init(int live);        /* open latest.log (previous run kept as previous.log), live socket */
void plat_log_start_writer(void);    /* the writer thread on core 1; before it, lines are written directly */
void plat_log_flush_now(void);       /* exit controller: drain the queue to card and socket now */
int plat_log_progress(uint32_t* head, uint32_t* tail); /* hang watch: line queue head and tail; 1 when the writer should drain */
void plat_log_io_suspect(void);      /* the writer is stuck: the crash path and the exit do no card or socket I/O */
void plat_log_hangtest(void);        /* hangtest=log: the writer stops draining */
void plat_hangtest_frame(uint32_t frame); /* crash.c: the hangtest switch fires at its frame */
void plat_log_exit_quiesce(void);    /* exit E8 start: plat_vlog does no blocking I/O from now (RAM ring only) */
void plat_log_stop(void);            /* normal exit: write everything, stop the writer */
void plat_log_crash_flush(void);     /* crash path: write the queue in the calling thread */
void plat_log_crash_close(void);     /* before svcExitProcess */
void plat_log_crash_sync(void);      /* one fsync of latest.log (the crash lines are written without one) */
void plat_log_console_ready(void);   /* the bottom console exists: show the lines kept until now */
void plat_log_poll(void);            /* accept a live-log client while the writer does not run */
unsigned plat_log_dropped(void);
int plat_log_sd_on(void);            /* latest.log is written on the card (logsd) */
/* DevUpdateConfig.virtual_read: the RAM log as "latest.log" while it is not on the card (plat/log.c) */
size_t plat_log_virtual_read(const char* rel, uint64_t off, void* out, size_t cap, uint64_t* total, void* user);
void plat_log_set_level(int level);
int plat_log_screen_level(void);
void plat_log_set_screen_level(int level); /* the bottom screen's own level; the log level is separate */
int plat_retail_keeps(const char* name); /* retail mode: retailkeep= names it (or it is always read) */
void plat_log_retail_now(int on);    /* retail mode switched in the Select menu: lines stop (1) or come back (0) at once */
/* Every log line (no sequence number) goes to fn, one call at a time, on the thread that writes the log
 * (the core 1 writer once it runs). For the devupdate queue's `until` pattern. */
void plat_log_set_line_hook(void (*fn)(const char* line));
void plat_console_lock(void);
int plat_console_trylock(void);
void plat_console_unlock(void);

/* crash.c (glue to libs/ctr-devkit/crash) */
void plat_crash_setup(void);         /* config and the main thread's handler, as early as the switches allow */
void plat_crash_init(void);          /* watchdog thread, boot crash tests */
void plat_stack_register(int slot, const char* name, unsigned size);
void plat_thread_register(const char* name, unsigned stack_bytes); /* call at a thread's entry (installs the handler) */
Result plat_thread_refusal(int priority, int core); /* thread.c: the Result of a refused threadCreate */
void plat_set_audio_abort(void (*fn)(void)); /* DSP release for the crash exit (no waiting on the audio thread) */
void plat_wd_quiesce(void);
const char* plat_thread_name_self(void); /* thread_reg.c: this thread's registered name ("?" if none) */
void plat_wd_stop_threads(void);     /* exit path: the watchdog monitor and the guard thread end (joined) */

/* thread_reg.c: every threadCreate is recorded (sdio.c wrap); the exit path reports the ones that did not end. */
int plat_threadreg_add(void (*entry)(void*));
void plat_threadreg_begin(int slot);
void plat_threadreg_end(int slot);
void plat_threadreg_name_self(const char* name);
void plat_threadreg_ending(void);    /* a thread that leaves through threadExit says so first */
void plat_threadreg_baseline(void);  /* boot: the threads so far are the system's, not counted */
void plat_threadreg_report(const char* why);
void plat_sd_stop(void);             /* sdio.c: flush, end the worker thread (joined) */
void plat_job_stop(void);            /* job.c: end the worker threads (joined) */
void plat_disc_stop(void);           /* disc.c: end the file thread (joined) */
void plat_audio_stop(void);          /* audio.c: end the audio thread, release the DSP (same as the atexit handler) */
void plat_gpu_stop_threads(void);    /* gpu.c: end the render thread (joined) */
uint32_t plat_wd_frames(void);       /* plat_wd_progress calls so far */

const char* plat_get_phase(void);    /* the last plat_set_phase text (what the game thread says it is doing) */
const char* plat_get_map_name(void); /* the last plat_set_map_name text ("-" before a map) */
int plat_options_menu_is_open(void);

/* boot.c: 1 for a development build (PORT3DS_VERSION contains "-dev"); the one test for it. */
int plat_is_dev_build(void);

/* arm9link.c: the ARM9 coprocessor channel (libs/ctr-devkit/arm9link; switch arm9link=1, dev builds, Debug mode only).
 * Every call is a no-op while the channel is off. */
void plat_a9l_init(void);                          /* boot: allocates the block when wanted */
int plat_a9l_on(void);                             /* the block exists */
void plat_a9l_beat(unsigned role, uint32_t stage); /* 0 main, 1 render, 2 decode (unused), 3 audio */
void plat_a9l_frame(uint32_t frame, uint64_t now_tick); /* the game thread, once per frame */
void plat_a9l_pause(int reason, int on);           /* reason bits: 1 HOME/sleep (gpuown), 2 held watchdog */
void plat_a9l_exit(void);                          /* E8 start, before the log quiesce */
int plat_a9l_vlog(int level, const char* fmt, va_list ap); /* 1 = written as a binary record (a9log=1 and an ARM9 answers) */

/* axiprobe.c: read-only probe of the Luma physical-memory mapping (switch axiprobe=1, dev builds, Debug mode only). */
void plat_axi_init(void);
void plat_axi_frame(uint32_t frame, uint64_t now_tick); /* the game thread, once per frame */
void plat_axi_pause(int on);                            /* HOME/sleep begin or end (gpuown) */
void plat_axi_exit(void);                               /* E8 start */

/* a9hb.c: the ARM9 hard-hang watchdog's heartbeat writer (switch a9hb=1, dev builds, Debug mode only; third_party/luma-watchdog
 * patch 0009). Every call is a no-op while it is off. */
void plat_a9hb_init(void);   /* boot: reads the switches, checks the mapping, logs the PXI_SYNC word */
int plat_a9hb_on(void);
void plat_a9hb_tick(void);   /* once per second, the crash library's monitor thread (crash.c health_check) */
void plat_a9hb_pause(int on); /* HOME/sleep begin (on = 1): writes 1 (the ARM9 disarms) */
void plat_a9hb_exit(void);   /* every exit path: writes 1 */

/* devupdate.c (glue to libs/ctr-devkit/devupdate; switch devupdate) */
typedef bool (*PlatRecoveryHook)(const char* report, void* user);
int plat_devupdate_enabled(void);
int plat_devupdate_wanted(void);     /* the option as set (or its default): what the next launch does */
void plat_devupdate_address(char* out, size_t n); /* "ip:port" while the server runs, else "" */
void plat_relaunch(void);            /* restart the title now with the current switches (does not return) */
int plat_save_busy(void);            /* 1 while the card layer has a save write queued or running */
void plat_devupdate_init(void);      /* starts the server when the switch is on */
void plat_devupdate_stop(void);
void plat_console_halt(void); /* plat_quit: no console print after this (the GPU goes down next) */
void plat_devupdate_frame(void);     /* game thread, each frame: pauses there during an update */
PlatRecoveryHook plat_devupdate_recovery_hook(void); /* for the crash handler; NULL when off */

/* gpuprobe_mode.c: dev tool inside the game CIA (switch gpuprobe; development builds only) */
int plat_gpuprobe_requested(void);   /* dev build and the switch is given */
int plat_gpuprobe_mode(void);        /* 1 once the probe mode runs (no game, no game GPU) */
void plat_gpuprobe_mode_run(void) __attribute__((noreturn));
int plat_no_game_gpu(void);          /* 1 when the game has no GPU of its own: probe/calib mode, or before plat_gpu_init (boot.c) */

/* calib_mode.c: dev tool inside the game CIA (switch calib; development builds only) */
int plat_calib_requested(void);      /* dev build and the switch is given */
int plat_calib_mode(void);           /* 1 once the benchmark mode runs (no game, no game GPU) */
void plat_calib_mode_run(void) __attribute__((noreturn));

/* menu.c: returns 1 while the Select menu is open (it consumed the input). */
int plat_menu_input(uint32_t held, uint32_t down);
void plat_qtm_usage(uint32_t* used, uint32_t* total); /* memplace.c: QTM RAM placed and available, bytes (0, 0 when not mapped) */
void plat_qtm_usage_live(uint32_t* used, uint32_t* total, uint32_t* pool); /* memplace.c: fixed placements + live pool textures */
uint32_t plat_vt_qtm_live_bytes(void); /* vramtex.c: live textures in the QTM pool, bytes (display only) */
int plat_qtm_texpool(void** base, uint32_t* bytes);   /* memplace.c: switch texqtm: the QTM pool of the texture tier (vramtex.c); 0: none */
void plat_gpu_place_manifest(void);         /* gpu.c: gpuplace reserves the renderer's late placements (memplace.c calls it) */
void plat_memplace_vram_open(uint32_t budget); /* memplace.c: gpuplace opens the VRAM tier (gpu.c, after the fixed targets) */
/* vramtable (memplace.c): the fixed VRAM table. Built once at boot from the renderer's fixed targets; with it on, no
 * VRAM allocation happens outside it (docs/PORT_3DS_60FPS_PATH.md item 3.3). */
typedef struct {
    void* efb_color;   uint32_t efb_color_bytes, efb_color_zone; /* the rows of the mode in force; the zone they sit at the start of */
    void* efb_depth;   uint32_t efb_depth_bytes, efb_depth_zone;
    void* screen;      uint32_t screen_bytes; /* the copy scratch lives inside it (efbpack) */
    uint32_t scratch_bytes;
    uint32_t stereo_right_bytes, stereo_dtarget_bytes;
} PlatVramFixed;
#define PLAT_VT_TIER_MAX 6 /* blocks 0 and 1: the rest of the EFB colour and depth zones; 2 and up: the free holes */
int plat_vtable_wanted(void);                          /* switch vramtable=1 */
int plat_vtable_build(const PlatVramFixed* fixed);     /* 1 when built; at boot after the fixed targets, again when the EFB rows change (resolution mode) */
void plat_vt_tier_changed(void);                       /* vramtex.c: the table's tier blocks changed: textures out of the arenas that differ (GPU idle) */
int plat_vtable_on(void);                              /* the table exists */
void plat_stereo_option_changed(int on);               /* stereo.c: the 3D effect option changed (options.c) */
void* plat_vtable_stereo(int which);                   /* 0 right eye target, 1 depth sample target; NULL: none */
void* plat_vtable_ct_alloc(uint32_t bytes);            /* copy target memory (a fixed slot); NULL: none free, use linear */
int plat_vtable_lend_state(int k);                      /* k-th big slot: -1 none, 0 target, 1 idle, 2 lent */
int plat_vtable_lend(int k, void** base, uint32_t* bytes); /* lend the k-th big slot when idle: 1 and its memory */
void plat_gpu_sync(void);                              /* gpu.c: wait until the render thread and the GPU are idle */
int plat_vt_slot_reclaim(const void* base);            /* vramtex.c: textures leave the lent slot at base, the GPU is done with it; 1 */
int plat_vtable_ct_free(const void* p);                /* 1 when p was a table slot */
int plat_vtable_tier(int i, void** base, uint32_t* bytes); /* texture tier block i (0..PLAT_VT_TIER_MAX-1), 0 when absent */
int plat_vtable_ct_stats(char* buf, int cap);          /* one line: slots in use, peaks, refusals */
void plat_vt_note_use(const void* tex);                 /* vramtex.c: a draw that never calls C3D_TexBind uses this texture */
void plat_vt_frame_native(void);                         /* vramtex.c: a native (gxsubmit) record was queued: the tier's frame step */
void plat_vt_note_target(const void* tex);             /* vramtex.c: this C3D_Tex is a copy target that got no VRAM (stays out of the census) */
void plat_gpu_ct_live(uint32_t* vram_n, uint32_t* vram_bytes, uint32_t* lin_n, uint32_t* lin_bytes); /* gpu.c: live copy targets */
uint32_t plat_gpu_submit_seq(void);             /* gpu.c: the last record handed to the render thread */
uint32_t plat_gpu_done_seq(void);               /* gpu.c: the last record done on the GPU (gpufence) */
/* gpu.c: GX display transfer (copy 0) or texture copy (copy 1) with a bounded wait, for C3D_Sync*. 0: a GPU reset came
 * first, the copy is not done (the caller skips its read). Needs libctru's bound GX queue to be citro3d's. */
int plat_gpu_xfer_sync(int copy, uint32_t* in, uint32_t indim, uint32_t* out, uint32_t outdim, uint32_t size, uint32_t flags);
void plat_gpu_clean(const void* p, uint32_t bytes); /* gpu.c: CPU-written data the GPU reads, out of the CPU cache (switch gpustore) */
/* GPU-read buffers (vertex and index arenas, streams, index pools): every allocation ends on a 16-byte boundary and
 * has PLAT_GPU_TAIL zeroed bytes after it, so a fetch past the last vertex or index (the hardware's read-ahead)
 * reads zeros of the same allocation, never other memory. PLAT_GPU_PADDED gives the bytes to allocate. */
#define PLAT_GPU_TAIL 256u
#define PLAT_GPU_PADDED(bytes) ((((uint32_t)(bytes) + 15u) & ~15u) + PLAT_GPU_TAIL)
void plat_gpu_pad_tail(void* p, uint32_t bytes); /* gpu.c: zero and clean [bytes, PLAT_GPU_PADDED(bytes)) of p */
uint32_t plat_gpu_vram_largest_kb(void);              /* gpu.c: the largest block vramAlloc can still give (probes; not every frame) */
void plat_tex_epoch_bump(void);      /* gpu.c (gxone): a texture object's data or size changed; any thread */
void plat_pause_grey(void);          /* pause look: the top screen's last frame, greyed and darker (both eyes); the game's next frame replaces it */
void plat_pause_release(void);
void plat_pause_begin_updater(int idle); /* the updater's pause, from its server thread: no GPU sync; greys the top screen only when idle (game thread parked) */
void plat_pause_begin(void);        /* a menu pauses the game thread: hold the watchdog, mute, grey the top screen */
void plat_pause_end(void);           /* ...and undo it, counting the time for plat_paused_ticks */
void plat_pause_add_ticks(uint64_t ticks);
void plat_pause_dump(int tick);      /* test aid: the frozen top screen as shots/pNNNNN.ppm */
void plat_updater_screen(int on);    /* the updater screen (devupdate) takes the whole bottom screen (on: cleared, the log and HUD go to their buffers only) or the previous screen returns (off) */
/* rows lines of 40 characters (+NUL each) with a colour kind per row (DevUpdateLineKind), drawn by the CPU (fbtext).
 * recovery: after a crash, no console lock, no screen-up check (the crash screen owns the bottom). */
void plat_updater_lines(const char* lines, const uint8_t* kinds, int rows, int recovery);
void plat_console_menu_mode(int on); /* on: a menu covers the whole screen and the log goes to a buffer only; off: HUD and log are repainted from the buffers. Caller holds the console lock */
void plat_console_log(const char* s, size_t n); /* the console writer's text, under the console lock: buffered, and shown unless a menu covers the screen */
void plat_menu_shot_tick(void);      /* switch shotbottom=N: bottom screen to shots/bNNNNN.ppm */

/* memplace.c */
void plat_memplace_init(void);
void plat_memplace_report(void);

/* boot.c */
int plat_started_by_netload(void);
void plat_cpu_limit_home_pressed(void); /* vblank thread: HOME seen, lower the limit now */
uint64_t plat_boot_tick(void);       /* svcGetSystemTick at process start */
void plat_cpu_limit_transfer(int on); /* devupdate: 30% while a transfer runs, then the game's limit */
void plat_cpu_limit_init(void);      /* core 1 time limit and the APT hook that lowers it on HOME/sleep */
void plat_set_gpu_shutdown(void (*fn)(void)); /* the GPU back end's teardown, for message screens */
void plat_cpu_limit_restore(void);   /* boot.c: back to the limit the process had (the exit's service state) */
void plat_cpu_limit_game(void);      /* boot.c: the game's own value (the exit's first state) */
int plat_devupdate_game_paused(void); /* devupdate.c: the game thread is parked at a frame boundary by an update */
/* exitctl.c (the exit controller) */
void plat_exit_start(void);          /* the controller thread and the last exit's record; once, early */
void plat_exit_init(void);
void plat_exit_mark_game_thread(void);  /* the calling thread runs game code (the main thread, each OS host thread) */
int plat_exit_is_game_thread(void);
void plat_exit_park_self(void) __attribute__((noreturn)); /* the game thread stops (synced) while the controller runs */
void plat_exit_frame_check(void);    /* plat_frame_poll: parks the game thread when another thread asked for an exit */
int plat_exit_stop_game_requested(void);
void plat_exit_test_frame(uint32_t frame); /* exitctl.c: the exittest switch fires at its frame */
uint32_t plat_exit_clamp_ms(uint32_t ms); /* a join or flush on the exit path: no longer than the state's budget */
void plat_exit_note_left_thread(void);    /* a join on the exit path timed out and left a thread running */
int plat_exit_left_names(char* out, size_t cap);                    /* thread.c: names of the threads a join left; their count */
int plat_exit_rejoin_left(uint32_t ms, char* out, size_t cap);      /* thread.c: join them again after the GPU close; how many still run */
int plat_gpu_rejoin_threads(uint32_t ms, char* names, size_t cap);                         /* gpu.c: the render thread, the same; how many still run */
int plat_gpu_left_render(void);           /* gpu.c: the render thread is still there after E3's join */
int plat_gpu_hung(void);                  /* gpu.c: a fence wait is overdue (a dead or hung GPU), else 0 */
void plat_exit_hang(PlatExitReason reason); /* a detected hang (no report): recovery flavour, then HOME or a devupdate relaunch */
void plat_exit_sd_suspect(void);          /* the card may hang: the exit record goes through a bounded helper */
void plat_exit_from_crash(int why);       /* the crash library's exit request (CrashExitWhy) */
void plat_exit_terminal(const char* what); /* the last resort when the controller is stuck: bounded, never a bare end */
void plat_exit_boot_screen(const char* text, void (*gpu_shutdown)(void)) __attribute__((noreturn));
int plat_gpu_exit_inflight(void);    /* gpu.c: GSP calls the exit makes right now */
void plat_set_gpu_abort(void (*fn)(void));    /* teardown for the crash screen: must not wait for other threads */
void plat_crash_gpu_down(void);
void plat_vblank_stop(void); /* vblank.c: stop and join the vblank thread before gspExit/gfxExit */

/* The ctr-devkit supervisor link is on (dev build, debug mode, no kill switch): boot.c. */
int plat_supervisor_link(void);

#endif
