/* PICA200 back end for the GX front end (include/plat/gpu.h), on citro3d.
 *
 * Threads: the game thread records a frame (commands and vertices); the
 * render thread (core 2 on the New 3DS, core 0 with switch gxsync) replays
 * it into citro3d while the game thread records the next one. Every
 * citro3d call is made on the render thread.
 *
 * The EFB: a 512x1024 render target in the screens' rotated layout (power of
 * two, so EFB copies can sample it). Its 480x800 corner is twice the top
 * screen; the game's EFB (608x480 for TTYD) sits in it with its left edge
 * 96 pixels in. Presenting is a display transfer of that region scaled by
 * half into a linear 256x400 buffer, then a texture copy that drops the
 * 16 unused columns into the 240x400 framebuffer: the image is centred on
 * the 400x240 top screen with black borders. With switch efbpack only the
 * picture's rows of that target are allocated (efb_pack_create).
 *
 * EFB coordinates (x right, y down, the game's) map to the rotated target
 * by efb_to_target(); vertex clip positions are rotated in the shader with
 * the same orientation (s_rot). The orientation was set from the gputest
 * self-test screenshots (switch gputest).
 */
#include <citro3d.h>
#include <malloc.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "ctrdk/gpureset.h"
#include "gpuown.h"
#include "gx_shbin.h"
#include "gx_entries.h"
#include "plat/gpu.h"
#include "plat/hud.h"
#include "plat/options.h"
#include "plat/owner.h"
#include "plat/pmu.h"
#include "pica_enc.h"
#include "pica_model.h"
#include "plat_internal.h"
#include "stereo.h"

/* The EFB target is TARGET_H rows (switch efb608: 608, else 1024), sampled as a texture through a VIEW_H = 1024 row view
 * at the colour buffer's address (the PICA samples only power-of-two sizes). Viewport pixel y of the target is memory
 * row TARGET_H - 1 - y, so texel v = (y + VIEW_V0) / VIEW_H with VIEW_V0 = VIEW_H - TARGET_H. */
/* Resolution mode (Options, Settings tab "Resolution"; switch resmode=0..4 overrides it; read once at boot,
 * include/plat/options.h PLAT_OPT_RES_*): 0 GC Native (the GC resolution above, pillarboxed), 1 GC Wide (the whole
 * 800x480 region: 96 more EFB columns on each side, the top screen filled), 2 3DS Native (the EFB rendered at half size
 * on both axes: 304x240 for TTYD, one top-screen pixel per EFB pixel, pillarboxed), 3 3DS Wide (400x240, the top screen
 * filled). 4 Performance (the 60 fps mode: the 4:3 picture
 * in a 400x304 EFB region, 0.6575 on x and 304/480 on y, the target 512 wide x 528 rows with the view 1024 rows, framing
 * as 0). Every size below is the scaled one; efb_to_target_rect scales the game's EFB coordinates (s_nk_x for x,
 * s_nk_y for y), so viewport, scissor, copy source rectangles and peeks need no other change. Copy targets keep the
 * game's size: the copy quad samples the smaller EFB with the linear filter.
 * Wide modes (s_wide_pad > 0): the GX layer (gx_state.c gx_wide_update) widens a full-width perspective viewport by
 * s_wide_pad EFB pixels on each side and scales the projection's x by 608 / (608 + 2 pad) (Hor+: the same vertical
 * field of view, more world at the sides; the centre 608 columns are the GC picture). Full-width clears and the
 * present cover the whole region; everything else (2D, copies, peeks) keeps the game's coordinates. */
static int s_resmode;
static float s_wide_pad; /* EFB pixels added on each side in the wide modes (96), else 0 */
static float s_nk_x = 1.0f, s_nk_y = 1.0f;
static int s_target_w = 512;
static int s_view_h = 1024;
static int s_region_w = 480;
#define TARGET_W s_target_w
static int s_target_h = 1024;
static int s_region_h = 800;  /* the part shown, rotated: 800 (the picture centred) or 608 (it fills the target) */
static int s_efb_xoff = 96;   /* (REGION_H - 608) / 2: TTYD's 608-wide EFB centred */
static int s_efb608;          /* switch efb608 */
/* Switch efbpack (temporary A/B, docs/PORT_3DS_SWITCHES.md; 0 off, 1 packed D24S8, 2 packed D24): the EFB target keeps
 * the 512x1024 geometry of efbpack=0 (the same viewport, scissor and texel coordinates, so the same pixels), but only
 * the memory rows of viewport rows [EFB_WIN_Y0, EFB_WIN_Y1) are allocated: the 608 EFB rows (96..703), the black row
 * on each side that the bilinear EFB copies read (95 and 704), rounded out to tiles. The rows outside are other VRAM
 * and the GPU never touches them: draws are scissored to the window (s_clip_y0/y1), the present is scissored to the
 * picture, the copies, captures and stereo read the window only. Depth D24 (2): stencil is never used. */
static int s_efbpack;
static int s_vtable; /* switch vramtable: the fixed VRAM table (memplace.c); implies efbpack=2 */
static PlatVramFixed s_vfixed; /* what efb_pack_create took, for the table */
static int s_win_y0 = 88, s_win_y1 = 712; /* (96 - 1) rounded down to 8, (96 + 608 + 1) rounded up to 8 (scaled by efbnative) */
#define EFB_WIN_Y0 s_win_y0
#define EFB_WIN_Y1 s_win_y1
static int s_clip_y0 = 0, s_clip_y1 = 800; /* viewport rows the scissor clamps to: the allocated rows */
static u32 s_win_m0 = 0, s_win_rows = 1024; /* allocated memory rows of the EFB target: [m0, m0 + rows) */
static int s_depth24;                        /* the depth buffer is D24 (3 bytes a pixel), else D24S8 */
#define TARGET_H s_target_h
#define VIEW_H s_view_h
#define VIEW_V0 (VIEW_H - s_target_h)
#define REGION_W s_region_w /* the part shown: twice the top screen, rotated (efbnative: scaled) */
#define REGION_H s_region_h
#define EFB_X_OFFSET s_efb_xoff

/* The sizes of one resolution mode (res_geom), the values behind the globals above. */
typedef struct {
    float nk_x, nk_y, wide_pad;
    int target_w, target_h, view_h, region_w, region_h, win_y0, win_y1, xoff;
} ResGeom;

static void res_geom(int mode, ResGeom* g) {
    const int half = mode == PLAT_OPT_RES_3DS || mode == PLAT_OPT_RES_3DS_WIDE;
    const int wide = mode == PLAT_OPT_RES_GC_WIDE || mode == PLAT_OPT_RES_3DS_WIDE;
    const int fast = mode == PLAT_OPT_RES_FAST;
    g->wide_pad = wide ? 96.0f : 0.0f;
    g->nk_x = half ? 0.5f : fast ? 0.6575f : 1.0f; /* EFB x, the target's rows (fast: 800 -> 526, 608 -> 400) */
    g->nk_y = half ? 0.5f : fast ? 304.0f / 480.0f : 1.0f; /* EFB y, the target's columns (480 -> 304) */
    g->target_w = fast ? 512 : (int)(512 * g->nk_y); /* a sampled target is a power of two wide: 304 columns in 512 */
    g->region_w = fast ? 304 : (int)(480 * g->nk_y);
    g->view_h = s_efb608 ? 1024 : fast ? 1024 : (int)(1024 * g->nk_x);
    if (wide) { /* the whole region: EFB x -96..703 */
        g->win_y0 = 0;
        g->win_y1 = (int)(800 * g->nk_x);
    } else {
        g->win_y0 = (int)((96 * g->nk_x - 1) / 8) * 8;
        g->win_y1 = ((int)(704 * g->nk_x + 1 + 7) / 8) * 8;
    }
    g->target_h = s_efb608 ? 608 : fast ? 528 : (int)(1024 * g->nk_x); /* fast: 526 rows rounded up to a tile */
    g->region_h = s_efb608 ? 608 : fast ? 526 : (int)(800 * g->nk_x);
    g->xoff = s_efb608 ? 0 : 96;
}

/* Make mode the resolution in force: every global that holds one of its sizes. */
static void res_set(int mode) {
    ResGeom g;
    res_geom(mode, &g);
    s_resmode = mode;
    s_wide_pad = g.wide_pad;
    s_nk_x = g.nk_x;
    s_nk_y = g.nk_y;
    s_target_w = g.target_w;
    s_region_w = g.region_w;
    s_view_h = g.view_h;
    s_win_y0 = g.win_y0;
    s_win_y1 = g.win_y1;
    s_target_h = g.target_h;
    s_region_h = g.region_h;
    s_efb_xoff = g.xoff;
    s_clip_y1 = s_region_h;
}
#define MAX_TEX 4096
/* Debug-mode census (gpuarena lines, gor_01, pik_00, gon_02 battle): one record held at most 42147 vertices, a single
 * draw at most 4096 * 6 (gx_draw.c's cap). When a record fills mid-frame, plat_gpu_alloc_vertices ends the segment and
 * goes on in the other record (bounded, never a crash): the arena is the peak x 1.5, rounded up. */
#define ARENA_VERTICES (64 * 1024)
#define RECORD_BYTES (512u << 10) /* two records fill the 1 MiB gx record budget in QTM */

#define INDEX_ARENA (192 * 1024) /* u16 indices of shader-path draws per record */
#define STREAM_PENDING 4096       /* stream frees waiting for the frames in flight */

enum { CMD_STATE_DELTA = 0x20, CMD_STATE = 1, CMD_FOG, CMD_DRAW, CMD_CLEAR, CMD_COPY, CMD_FRAME_END, CMD_SEGMENT_END, CMD_VSH_CONST, CMD_VSH_DRAW,
       CMD_VSH_LIGHT, CMD_VSH_DRAWP,
       /* gxonehop (the one-hop section below): PICA words the recording thread wrote, and the few steps only the
        * render thread can take (citro3d calls) */
       CMD_OH_WORDS = 0x30, CMD_OH_FLUSH, CMD_OH_UNIF, CMD_OH_CAPTURE, CMD_OH_MARK };
#define CMD_DRAW_DROP 0x80000000u /* gxonehop: CMD_DRAW count bit, the gpudrawcut/gpudrawskip filter dropped the draw */

/* CMD_VSH_DRAW body */
typedef struct {
    const void* stream;
    u32 layout, scales, cull;
    u32 first, count; /* indices in the record's index arena */
} VshDraw;

/* CMD_VSH_DRAWP body: a draw whose indices stay in linear memory (a prebuilt batch, front end switch gxbatch) */
typedef struct {
    const void* stream;
    u32 layout, scales, cull;
    const u16* idx;
    u32 count;
} VshDrawP;

typedef struct {
    u16 type;
    u16 size;
} CmdHead;

typedef struct {
    u8* data;
    u32 used;
    PlatGpuVertex* verts;
    u32 nverts;
    u16* idx; /* index arena (linear) of the shader-path draws */
    u32 nidx;
    int present;
    int shot;          /* plat_gpu_shot: capture this record's frame to shot_path (set at submit, with present) */
    char shot_path[48];
    /* stream ranges the CPU wrote for this record: flushed by the render thread before it replays (a flush is a
     * blocking GSP request; on the recording thread it cost 5-8% of its time) */
    struct {
        uintptr_t lo, hi;
    } dirty[32];
    u32 ndirty;
    u32 seq; /* submit number (gpufence) */
    u64 t_end; /* present records: svcGetSystemTick at plat_gpu_frame_end (the game frame's end), for the pacing counters */
    u32 frame; /* game frame (s_frame_counter) at submit, for the gpudump files */
    /* gxonehop */
    u32* ow;                   /* the record's PICA words (CMD_OH_WORDS and CMD_OH_MARK point into it) */
    u32 now;                   /* words used */
    u8* side;                  /* gxonehop=2: the one-hop commands, compared with the gxdirect replay, not replayed */
    u32 side_used;
    s32 oh_split;              /* byte offset in data of the last stereo mark (gxonehop=1), -1: none */
    u32 oh_tail_draws, oh_tail_z; /* draws after that mark, and those of them writing depth (stereostats) */
    int st_on;                 /* the stereo master flag at the record's start (stereo.h); off: no marks, always mono */
    int oh_st;                 /* gxstereo: the game thread saw 3D on at the record's start (marks written) */
    u32* tv_w;                 /* gxstereo=4: the tail start built at the record's end (past `now`), compared when the record comes back */
    u32 tv_n, tv_n1, tv_full;
    const void* tv_lay;
    s32 tv_off;
    void* caps[256];           /* the CMD_OH_CAPTURE bodies the render thread fills (imported at reuse) */
    u32 ncaps;
    /* gxchunk=2: the per-draw words beside each batch chunk (ckref), the chunks' places in ow and ckref, and per draw
     * the end of its words in each (ckend: pairs) */
    struct CkReg* ckr;
    u32* ckref;
    u32* ckend;
    u32 nckr, nckref, nckend;
    int ckover; /* a verify buffer overflowed: the record is not compared */
    /* gxcall: the chunk calls in ow (for the render thread's copy when a run cannot be submitted, and the verify) */
    struct CkCall* calls;
    u32 ncall;
    u32 xcall;  /* the words the calls stand for less their own: the record as copied stays within s_oh_words */
    u32 owphys; /* physical address of ow */
    /* gpukick (the gpukick section after ns_frame): the record is handed to the render thread in pieces while it is written */
    volatile u32 kick_used;    /* bytes of data the render thread may already stream (a command boundary; the release store) */
    u32 kick_nv, kick_ni, kick_nd, kick_now; /* vertices, indices, dirty ranges and frame-list words at that point */
    u32 kseq;                  /* the seq the record gets at submit, from the first piece on (0: no piece yet) */
    u32 kick_words, kick_n;    /* writer: frame-list words at the last piece, pieces handed over */
    volatile int kick_decl;    /* the render thread (or the writer) will not stream this record */
    int kick_final;            /* render thread: the record's last piece was streamed (stale requests are dropped) */
    u8 kick_commit;            /* writer: a piece was handed over */
    u8 nn;                     /* writer: a command no native frame holds was written */
    u8 clr_full;               /* writer: the record holds a clear of the whole EFB (colour and depth): drawing it again from its start is exact */
} Record;

/* GPU fence for the records (switch gpufence, default 1). The game thread refills a record's vertex and index
 * arenas (linear memory the GPU reads) right after handing over the next one; the render thread's
 * C3D_FrameEnd only queues the GPU work. C3D_FrameBegin waits until the queued work has finished, so once the
 * render thread is past it for record S, record S - 1 is done on the GPU: s_gpu_done_seq says so, and submit
 * waits for it before reusing that record's memory. Before, only the vblank wait of C3D_FRAME_SYNCDRAW on the
 * render thread kept the GPU ahead of the CPU, and only when there was one record per frame.
 * Switch gpusyncall=1: every record takes the vblank wait (the behaviour before Step 1). */
static int s_gpu_fence = 1, s_sync_all;
static u32 s_submit_seq, s_gpu_done_seq;
static LightEvent s_fence_ev;

uint32_t plat_gpu_submit_seq(void) { return __atomic_load_n(&s_submit_seq, __ATOMIC_ACQUIRE); }
uint32_t plat_gpu_done_seq(void) { return __atomic_load_n(&s_gpu_done_seq, __ATOMIC_ACQUIRE); }

static void gpu_done_publish(u32 seq) {
    __atomic_store_n(&s_gpu_done_seq, seq, __ATOMIC_RELEASE);
    LightEvent_Signal(&s_fence_ev);
}

/* Hang diagnosis: the render thread's phase and the record it works on, and the last plat_gpu_* call the game
 * thread entered. The watchdog report prints both (plat_gpu_phase_line); gpu_fence_wait logs them on a timeout. */
static u32 s_frame_counter;
static volatile int s_busy;
static volatile u32 s_rphase, s_rseq;
static const char* volatile s_gmark = "none";
/* render phases: 0 idle, 1 C3D_FrameBegin, 2 replay, 3 replay after a copy or a gxdirect step, 4 reap_targets,
 * 5 C3D_RenderTargetDelete, 6 copy, 7 C3D_FrameEnd, 8 gxdirect capture (citro3d setters into the scratch buffer),
 * 9 gxdirect shader draw */
#define RPHASE(n) (s_rphase = (n))
#define GMARK(name) (s_gmark = (name))

const char* plat_gpu_phase_line(void) {
    static char buf[160];
    snprintf(buf, sizeof(buf), "gpu: render phase %lu rec %lu busy %d done %lu game frame %lu last gpu call %s",
             (unsigned long)s_rphase, (unsigned long)s_rseq, (int)s_busy, (unsigned long)s_gpu_done_seq,
             (unsigned long)s_frame_counter, s_gmark);
    return buf;
}

/* plat/gpudump.c */
void plat_gpudump_init(void);
void plat_gpudump_record(u32 seq, u32 frame, const void* verts, u32 vert_bytes, const void* idx, u32 idx_bytes);
void plat_gpudump_record_list(u32 seq, u32 frame, const u32* addr, u32 words, const void* verts, u32 vert_bytes,
                              const void* idx, u32 idx_bytes);
extern void (*plat_gpudump_list_hook)(const u32* w, u32 bytes);
void plat_gpudump_hang(u32 seq, u32 done, u32 game_frame, const char* phase_line);
int plat_gpudump_test_hang(u32 frame);
extern int plat_gpudump_filter_on;
#define plat_gpudump_draw_filter(f, s, i) (!plat_gpudump_filter_on || plat_gpudump_draw_filter_fn(f, s, i))
int plat_gpudump_draw_filter_fn(u32 frame, u32 seq, u32 idx); /* switches gpudrawcut / gpudrawskip: 0 drops the draw */
int plat_gpudump_test_hang_from(u32 frame);
static void gpudump_note(void);
static void stall_point(int thread, u32 frame); /* switch stalltest */
/* switch gpuhangloc=N (Debug mode; temporary, see docs/PORT_3DS_SWITCHES.md): the GX queue entry the GPU stops at */
extern u32 __C3D_Context[]; /* citro3d's context: its first member is the GX queue (gxCmdQueue_s) */
static void hangloc_begin(int new_record);
static void hangloc_tick(void);
static void hangloc_end(void);
static void hangloc_split_note(u16 entries_before);
static void hangloc_list_note(const u32* w, u32 nwords);
static void hangloc_report(void);

static volatile int s_fence_overdue; /* a fence wait passed its first 2 s timeout and is still waiting */
extern volatile int plat_gpu_closed;  /* exit E4: no GPU or GSP call from the app's threads after it */
Result exitgpu_hang_reset(void);
static volatile int s_dead;          /* gpu_abort ran (crash screen, or an exit with a hung GPU); defined with the render thread */
static int gpu_reset_try(const char* why);
/* GPU hang reset (gpu_reset_try on the game thread, gpu_reset_apply on the render thread) */
static GpuResetLimiter s_reset_lim;
static volatile u32 s_reset_req, s_reset_seen; /* requested, applied by the render thread */
static u32 s_reset_count;                       /* resets so far (the counter in the log) */
static int s_hang_recover, s_hang_times = 1, s_hang_fired; /* switches gpuhangrecover, gpuhangtimes (test aid) */

/* Threads inside gpu_fence_wait (gxsplit's stuck detector reads it: a decode thread in a fence wait is waiting for the GPU,
 * whose hang recovery below has its own bounds; docs/PORT_3DS_GXSPLIT_STALL.md). One add on entry and one on exit. */
static volatile u32 s_fence_waiters;
/* The GPU is proven hung: a fence wait passed its 2 s timeout and still waits. Read by the devupdate "reboot" command to
 * choose between the normal bounded exit (healthy GPU) and the console reboot (dead GPU only). */
int plat_gpu_hung(void) { return __atomic_load_n(&s_fence_overdue, __ATOMIC_ACQUIRE) != 0; }
int plat_gpu_fence_waiting(void) { return __atomic_load_n(&s_fence_waiters, __ATOMIC_RELAXED) != 0; }

static void gpu_fence_wait(u32 seq) {
    __atomic_fetch_add(&s_fence_waiters, 1u, __ATOMIC_RELAXED);
    /* Bounds (docs/PORT_3DS_EXIT_ROOTCAUSE.md RC6, H4): after the exit closed the GPU the wait ends at once; in a render
     * phase that is not a GPU wait the loop warns at 3 s and asks for a recovery exit at 10 s of OWNED time (HOME and
     * sleep do not count), instead of waiting for ever. */
    const u32 own0 = gpuown_owned_ms();
    int warned = 0;
    while ((s32)(__atomic_load_n(&s_gpu_done_seq, __ATOMIC_ACQUIRE) - seq) < 0) {
        if (__atomic_load_n(&plat_gpu_closed, __ATOMIC_ACQUIRE)) {
            break;
        }
        LightEvent_Clear(&s_fence_ev);
        if ((s32)(__atomic_load_n(&s_gpu_done_seq, __ATOMIC_ACQUIRE) - seq) >= 0) {
            break;
        }
        u64 tw = svcGetSystemTick();
        /* Not after gpu_abort (s_dead): the crash screen is up and the render thread is parked for good, so the wait
         * cannot end. A hang dump (SD writes beside the crash report) and a GPU core reset under the crash screen
         * would only do harm. */
        if (LightEvent_WaitTimeout(&s_fence_ev, 2000000000LL) != 0 && svcGetSystemTick() - tw >= SYSCLOCK_ARM11 * 3 / 2 &&
            !s_dead) {
            PLOG_W("gpu: fence wait for seq %lu: done seq %lu, busy %d, game frame %lu, render phase %lu (rec %lu)",
                   (unsigned long)seq, (unsigned long)__atomic_load_n(&s_gpu_done_seq, __ATOMIC_ACQUIRE),
                   (int)s_busy, (unsigned long)s_frame_counter, (unsigned long)s_rphase, (unsigned long)s_rseq);
            if (s_rphase != 1) {
                /* the render thread is not waiting for the GPU (see gpu_reset_try): no hang dump, no reset */
                const u32 owned = gpuown_owned_ms() - own0;
                if (owned >= 3000u && !warned) {
                    warned = 1;
                    PLOG_W("gpu: fence wait for seq %lu: %lu ms owned time with the render thread in phase %lu", (unsigned long)seq,
                           (unsigned long)owned, (unsigned long)s_rphase);
                }
                if (owned >= 10000u) {
                    PLOG_E("gpu: fence wait for seq %lu: the render thread never reached the GPU in %lu ms: recovery exit",
                           (unsigned long)seq, (unsigned long)owned);
                    plat_exit_hang(PLAT_EXIT_HANG_GPU);
                    break;
                }
                continue;
            }
            __atomic_store_n(&s_fence_overdue, 1, __ATOMIC_RELEASE);
            /* First timeout: the command list of the record the GPU is stuck on, to sdmc:/3ds/ttyd/gpuhang/. The
             * memory dump can take seconds on the SD card: the watchdog is held meanwhile, so the reset below
             * still runs (before, the watchdog ended the process during the dump and no reset was tried). */
            plat_wd_hold(1);
            plat_gpudump_hang(seq, __atomic_load_n(&s_gpu_done_seq, __ATOMIC_ACQUIRE), s_frame_counter,
                              plat_gpu_phase_line());
            hangloc_report();
            plat_wd_hold(0);
            /* Reset the GPU and let the render thread rebuild citro3d: the wait then ends (done seq moves on). */
            gpu_reset_try("fence wait");
            /* No reset ends this wait (the limiter gave up, or the GPU stays dead): the watchdog report is the first
             * answer; this is the same exit from the app's own side, at twice the watchdog limit (30 s at least). */
            static u32 s_bound_ms;
            if (s_bound_ms == 0) {
                const u32 w = (u32)plat_switch_int("wdog", 10) * 2000u;
                s_bound_ms = w < 30000u ? 30000u : w;
            }
            if (gpuown_owned_ms() - own0 >= s_bound_ms) {
                PLOG_E("gpu: fence wait for seq %lu: no end in %lu ms of owned time: hang exit", (unsigned long)seq,
                       (unsigned long)s_bound_ms);
                plat_exit_hang(PLAT_EXIT_HANG_GPU);
                break;
            }
        }
    }
    __atomic_store_n(&s_fence_overdue, 0, __ATOMIC_RELEASE);
    __atomic_fetch_sub(&s_fence_waiters, 1u, __ATOMIC_RELAXED);
}

typedef struct {
    C3D_Tex tex;
    u8 live;
    u8 is_target;
    u8 pending_free;
    u8 via_scratch; /* a copy target in linear memory, filled through the VRAM scratch target */
    u8 dt_busy;     /* texdt: transfer jobs (queued, in flight or being verified) that use this memory: not freed meanwhile */
    u8 pooled;      /* the data is the big-texture pool (tex_init_lin), not citro3d's allocation */
    u8 ct_table;    /* vramtable: a copy target's memory is a slot of the fixed VRAM table, not citro3d's allocation */
    u8 ct_vram;     /* a copy target whose memory is VRAM (a table slot or citro3d's) */
    u32 free_after_frame;
    C3D_RenderTarget* target;
} TexSlot;

/* switch gxlatefence (docs/PORT_3DS_SWITCHES.md; temporary A/B, default 0): the frame end's hand-over of the record and the
 * wait for the GPU to finish the record that is refilled next are two steps. With the switch on, the decode thread (gxback)
 * hands the frame's record over, runs the rest of the frame end that does not touch the new record (texture cache aging,
 * vertex shader group upkeep), and only then waits for the GPU and prepares the new record (plat_gpu_frame_finish). The
 * game thread waits for gxback at the frame end (the drawdone fence), so the time of those steps is no longer added
 * behind the GPU wait. s_fin_pending: the new record is not ready yet (only the decode thread sets or reads it). */
static int s_latefence;
static int s_fin_defer, s_fin_pending;
static u64 s_fin_t0, s_late_ovl_t, s_late_n; /* hand-over tick; overlapped ticks and frames (read by plat_gpu_stats) */
static void submit_finish(void);
static void fin_now(void);
static inline void fin_if_pending(void) {
    if (__builtin_expect(s_fin_pending, 0)) {
        fin_now();
    }
}

static Record s_rec[2];
/* gpukick counters: writer side (pieces handed over, records that went on as a segment because of a command a native frame does
 * not hold) and render side (pieces streamed, records declined at the first piece, mid-frame restarts of the GX queue) */
static struct {
    u32 req, badseq;                                           /* writer */
    u32 replays;                                               /* render thread: streamed records drawn again whole (a command a native frame lacks) */
    u32 pieces, started, declined, restarts, failed, gap_us, flush_us; /* render thread */
} s_kst;
static int s_cur;
static LightEvent s_submit, s_done;
static volatile int s_busy;
static int s_render_idx; /* record the render thread replays; set before s_busy */
static Thread s_thread, s_gp_thread;
static int s_threaded;
static volatile int s_render_quit; /* exit path: the render thread and the sampler return (also from a park) */
static C3D_RenderTarget* s_efb;
static DVLB_s* s_dvlb;
static shaderProgram_s s_prog;
static int s_uloc_rot0, s_uloc_rot1;
/* shader path (vsh) uniforms */
static int s_uloc_tg[3]; /* the bools of the three texture units (-1: the shader has none); always true: the entry points choose the units */
/* The texture units that do work are chosen by the shader's entry point, one write of GPUREG_VSH_ENTRYPOINT in the
 * draw's words, not by the tg bools (a bool change goes through citro3d and ends the command list). s_ent_off: the
 * main offsets of the entries ent0, ent1, ent3, ent7 (gx_entries.h). s_vshent is 1 with gxonehop=1 and gxstereo below
 * 3; the other paths run `main` with every unit on. */
static int s_vshent;
static u32 s_ent_off[4];
static int s_uloc_vsh, s_uloc_clip, s_uloc_texrow, s_uloc_texsel, s_uloc_vscale, s_uloc_clrmix, s_uloc_matclr;
/* GX lighting in the shader (PlatGpuVshLight) */
static int s_uloc_lit, s_uloc_eyerow, s_uloc_nrmrow, s_uloc_amb, s_uloc_dmode, s_uloc_amode, s_uloc_lpos, s_uloc_ldir,
    s_uloc_lcol, s_uloc_lka, s_uloc_lkk, s_uloc_lcount, s_uloc_ambmix, s_uloc_lsel;
static int s_uloc_post, s_uloc_postf; /* post-transform texture matrices (gxvshpost) */
static u32 s_last_vlight_id; /* the light block last recorded in the current record (0: none) */
static int s_uloc_tgsrc;
static PlatGpuVshLight s_last_vlight;
static C3D_AttrInfo s_attr;
static TexSlot s_tex[MAX_TEX];
static u32 s_tex_epoch;              /* gxone: bumped when a slot is used again or a texture's data moves */
static u32 s_tex_seen[MAX_TEX / 32]; /* slots that held a texture before (under s_tex_lock) */
/* Bound to texture units the draw does not use: citro3d's C3D_TexBind
 * cannot take NULL (it reads the texture's type). 8x8 opaque white. */
static C3D_Tex s_blank_tex;
static LightLock s_tex_lock;
static u32 s_frame_counter;
static PlatGpuState s_last_state;
static int s_last_state_valid; /* s_last_state was recorded in the current record */
static u32 s_last_fog_hash;
static u32 s_last_fog_id; /* PlatGpuState.fog_lut_id of the last LUT sent (0: s_last_fog_hash is) */
static PlatGpuStats s_stats, s_stats_frame;

/* texbw=N (Debug switch, default 0): every N frames a "texbw draws:" line. At each draw call (plat_gpu_draw and the three
 * vsh draw entries; a merged draw counts as a call) the textures of the current state's three units count: one unit
 * sample = one draw x the texture's level-0 bytes and texels (the most a draw can read, not what it reads), split by
 * memory (VRAM = data address in the VRAM window), by format and by mip chain. Texture units the draw does not use
 * may still count. The C3D_TexBind counters of vramtex.c ("texbw:") miss the draws a pica_enc block binds. */
static u32 s_bw_every, s_bw_frames;
static struct {
    u32 draws, unit_draws, mip_draws;
    u64 bytes_lin, bytes_vram, texels, fmtb[16], fmtt[16];
} s_bwg;
static void bw_note(void) {
    if (__builtin_expect(s_bw_every == 0, 1)) {
        return;
    }
    s_bwg.draws++;
    for (int u = 0; u < 3; u++) {
        u32 h = s_last_state.tex[u].handle;
        if (h == 0 || h >= MAX_TEX || s_tex[h].tex.data == NULL) {
            continue;
        }
        const C3D_Tex* t = &s_tex[h].tex;
        u64 texels = (u64)t->width * t->height, bytes = t->size;
        u32 f = (u32)t->fmt & 15;
        s_bwg.unit_draws++;
        s_bwg.texels += texels;
        s_bwg.fmtb[f] += bytes;
        s_bwg.fmtt[f] += texels;
        if ((u32)t->data >= 0x1F000000u && (u32)t->data < 0x1F600000u) {
            s_bwg.bytes_vram += bytes;
        } else {
            s_bwg.bytes_lin += bytes;
        }
        s_bwg.mip_draws += t->maxLevel != 0;
    }
}
static void bw_frame(void) {
    static const char* const k_f[14] = {"RGBA8", "RGB8", "RGBA5551", "RGB565", "RGBA4", "LA8", "HILO8",
                                        "L8",    "A8",   "LA4",      "L4",     "A4",    "ETC1", "ETC1A4"};
    if (s_bw_every == 0) {
        return;
    }
    s_bw_frames++;
    if (s_bw_frames < s_bw_every) {
        return;
    }
    u32 f = s_bw_frames;
    char line[400];
    int n = 0;
    for (int k = 0; k < 14 && n < (int)sizeof(line) - 64; k++) {
        if (s_bwg.fmtt[k] != 0) {
            n += snprintf(line + n, sizeof(line) - (size_t)n, " %s %luKB/%luKtexel(%lu.%02lu B/t)", k_f[k],
                          (unsigned long)(s_bwg.fmtb[k] / f >> 10), (unsigned long)(s_bwg.fmtt[k] / f >> 10),
                          (unsigned long)(s_bwg.fmtb[k] / s_bwg.fmtt[k]), (unsigned long)(s_bwg.fmtb[k] * 100 / s_bwg.fmtt[k] % 100));
        }
    }
    PLOG_I("texbw draws: per frame %lu draw calls, %lu texture samples (%lu of mipped textures); sampled %lu KB (linear %lu, VRAM %lu), "
           "%lu K texels; by format:%s",
           (unsigned long)(s_bwg.draws / f), (unsigned long)(s_bwg.unit_draws / f), (unsigned long)(s_bwg.mip_draws / f),
           (unsigned long)((s_bwg.bytes_lin + s_bwg.bytes_vram) / f >> 10), (unsigned long)(s_bwg.bytes_lin / f >> 10),
           (unsigned long)(s_bwg.bytes_vram / f >> 10), (unsigned long)(s_bwg.texels / f >> 10), n ? line : " none");
    memset(&s_bwg, 0, sizeof(s_bwg));
    s_bw_frames = 0;
}
static int s_rot;              /* orientation mode, see efb_to_target */
static u32 s_shots_every, s_shots_left, s_shots_from;
/* switch gxmerge (default 1): a draw that continues the previous one in the
 * vertex arena, with no command between them, extends its CMD_DRAW */
static int s_merge = 1;
static u32* s_last_draw;              /* body of the last command when it is a CMD_DRAW */
static PlatGpuVertex* s_last_alloc;   /* the last plat_gpu_alloc_vertices block, until its draw */
static VshDraw* s_last_vdraw;         /* body of the last command when it is a CMD_VSH_DRAW */
static VshDrawP* s_last_vdrawp;       /* body of the last command when it is a CMD_VSH_DRAWP from plat_gpu_vsh_drawl */
static PlatGpuVshConst s_last_vconst;
static int s_last_vconst_valid;       /* s_last_vconst was recorded in the current record */
static u32 s_last_vconst_id;
static struct {
    void* p;
    u32 frame;
} s_stream_pending[STREAM_PENDING];
static u32 s_stream_npending, s_stream_bytes;
/* Guards s_stream_pending and s_stream_npending (docs/PORT_3DS_CORESPLIT.md "S3 audit"): the stream allocator is
 * reached from the game thread and, under gxsplit, from the back-end thread. LightLock: an uncontended lock or
 * unlock is one exclusive load/store pair, no system call. The value 1 is what LightLock_Init sets (unlocked). */
static LightLock s_stream_lock = 1;
static int s_depth_shots; /* switch gxdepthshot: every shot also saves the depth buffer */

/* ---- Orientation ----
 * EFB pixel (x, y) -> target pixel. Mode 0 is the layout citro3d uses for
 * the top screen (target x runs down the screen from the bottom edge... );
 * modes 1-3 rotate further. Default from the gputest screenshots. */
static void efb_to_target_rect(float x, float y, float w, float h, float* tx, float* ty, float* tw, float* th) {
    /* efbnative: the game's EFB coordinates scaled into the smaller target (s_nk_x, s_nk_y are 1.0f otherwise) */
    float ex = (x + EFB_X_OFFSET) * s_nk_x;
    w *= s_nk_x;
    y *= s_nk_y;
    h *= s_nk_y;
    switch (s_rot) {
    case 1:
        *tx = y;
        *ty = ex;
        break;
    case 2:
        *tx = REGION_W - (y + h);
        *ty = REGION_H - (ex + w);
        break;
    case 3:
        *tx = y;
        *ty = REGION_H - (ex + w);
        break;
    default:
        *tx = REGION_W - (y + h);
        *ty = ex;
        break;
    }
    *tw = h;
    *th = w;
}

static void rot_uniforms(void) {
    /* clip (x, y) -> target clip; mirrors efb_to_target_rect */
    C3D_FVec r0, r1;
    switch (s_rot) {
    case 1: r0 = FVec4_New(0, -1, 0, 0); r1 = FVec4_New(1, 0, 0, 0); break;
    case 2: r0 = FVec4_New(0, 1, 0, 0); r1 = FVec4_New(-1, 0, 0, 0); break;
    case 3: r0 = FVec4_New(0, -1, 0, 0); r1 = FVec4_New(-1, 0, 0, 0); break;
    default: r0 = FVec4_New(0, 1, 0, 0); r1 = FVec4_New(1, 0, 0, 0); break;
    }
    C3D_FVUnifSet(GPU_VERTEX_SHADER, s_uloc_rot0, r0.x, r0.y, r0.z, r0.w);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, s_uloc_rot1, r1.x, r1.y, r1.z, r1.w);
}

/* ---- Recording (game thread) ---- */

static void flush_segment(void);

/* Switch gxonehop (stage 5, PORT_3DS_GX_PERF.md; the one-hop section below): 0 off; 1 the recording thread writes
 * the shader path's PICA words itself (the render thread copies them); 2 as gxdirect=1, and the words of mode 1 are
 * built too and compared with the replay's. */
static int s_onehop;
static void oh_close(void);       /* the open run of words becomes a CMD_OH_WORDS */
static void oh_event(void);       /* something the record would hold came: no draw merges across it */
/* a CPU-path draw the replay skips (no state in the record, under 3 vertices), one it draws through citro3d, a
 * clear, a copy */
enum { OHC_DRAW0, OHC_DRAW, OHC_CLEAR, OHC_COPY };
static void oh_c3d_cmd(int what); /* before the command: stereo mark, gxonehop=1 the state as a CMD_STATE */
static void oh_after_c3d(int what);
static int oh_cpu_draw_keep(void); /* gxonehop=1: the gpudrawcut/gpudrawskip filter for a CPU-path draw */
static void oh_need_room(u32 bytes, u32 words);
static void oh_fog(const float* lut129);
static void oh_const(const PlatGpuVshConst* c);
static void oh_light(const PlatGpuVshLight* l);
static void oh_draw(const void* stream, u32 layout, u32 scales, u32 cull, const u16* idx, u32 count, int drawp,
                    int merged);
static void oh_record_start(void);
static void oh_record_end(int present);
static void oh_import(Record* r);
static void oh_log(void);
static int oh_init(void);
static int s_oh_state_pending; /* the state changed since the words last sent it (mirrors the replay's) */
static int s_one; /* switch gxone (GX native step 2; the gxone section after oh_import) */
static int s_chunk; /* switch gxchunk (GX native step 3; the gxchunk section after the gxone section) */
static int s_call;  /* switch gxcall (GX native step 5: batch chunks called, not copied; the gxcall parts of gxchunk) */
static int s_immfl; /* switch gximmfl (GX native step 4; the gximmfl section after plat_gpu_chunk_draw) */
/* switch gxstereo (GX native step 6; gxonehop=1, so gxone/gxchunk/gximmfl): 1 writes the stereo marks only in a
 * record whose start saw 3D on (stereo_maybe); a mono record then has no mark, no full state sent again after it,
 * no citro3d flush and no list split at it. 2: marks as 0, and counts what 1 would change (see oh_stereo_log). */
static int s_gxstereo;
/* switch gpukick (the gpukick section after ns_frame; temporary A/B): 0 off, else the piece policy. The record writer hands a
 * native record to the render thread in pieces while it still writes it. */
static int s_kick;
static void kick_check(Record* r);
/* switch gxonelist (stage 2, docs/PORT_3DS_PICA_RENDER_DESIGN.md): 1 a native frame is one command list (the runs of words
 * are copied behind the block words; no list end between them; a framebuffer flush before a clear and before the present
 * after draws), 2 as 1 and the record is cut once in the middle (streaming: the first half goes to the GPU while the
 * recording side writes the second). Needs gxsubmit=1 and gxcall=0. */
static int s_onelist;
/* switch spgpu (SP frame structure, docs/PORT_3DS_GPUCOST.md "SP draw-less chunks and draw count"): 1 turns on, in the
 * native frame, (a) a full-region clear of the EFB as a memory fill (GX_MemoryFill, no clear quad list), (b) buffer 0's
 * offset word alone when only the stream changes and the layout stays (no attribute-buffer block). 0 off. */
static int s_spgpu;
static struct {
    u32 layoff, layblk, fills, quads; /* offset-only layout writes, layout blocks, clears as memory fills, clears as quads */
} s_spg;
static u32 s_ol_total, s_ol_pre; /* words of the last frame's lists; words of this frame's records already submitted */
static int s_ol_cut;             /* this frame was cut */
/* native submit: the GPU's idle time between queues (cumulative; render thread writes, plat_gpu_stats reads) */
static struct {
    u32 idle, late, flush, ents, runs;
} s_nsi;
static u32 s_ns_idle_last, s_ns_late_last, s_ns_flush_last; /* the last run's idle, late and flush times (gpuprof's line) */
/* gxstereo=3 (tail start) and 4 (its verify): see the gxstereo section after oh_mark */
static u32 s_oh_markw = 640; /* arena words kept free at a draw for a mark (3: its tail start) */
static struct {
    u32 tail_marks, tail_built, tail_words, tail_bad, nodefer; /* 3: marks left empty, tail starts written, their words,
                                                                * frames drawn in mono as no start could be built, marks
                                                                * written in full as the model held a block with no id */
    u32 marks, skipped, mono_recs;   /* game thread: marks written, marks 1 leaves out, records started in mono */
    u32 st_frames, late, mono_frames; /* render thread: stereo frames, of them from a mono-started record (2: what 1
                                        * shows in mono), 3D wanted but no split (1: the frame after 3D went on) */
} s_gst;
static int s_ck_tier_linear = 1; /* the frame list is in linear memory (C3D_FrameEnd(0) flushes it) */
static void ck_verify(Record* r);
static void st_verify(Record* r);
static PicaModel *s_tv_a, *s_tv_b, *s_tv_c; /* gxstereo=4 */
static void ck_log(u32 frames);
static u32 s_one_cur[3];
static void one_vfy(int c, const u32* key, const PlatGpuState* st, int key_sends);
static int oh_state_one(const PlatGpuState* st);
struct OhCap;
static void one_import(const struct OhCap* b);
static void one_log(u32 frames);
static const u16* s_oh_idx_end; /* index end (arena or linear range) of the last mergeable shader draw (gxonehop=1) */

/* the commands a native frame (ns_shape) holds */
static inline int cmd_native(u16 type) {
    return type == CMD_OH_WORDS || type == CMD_OH_FLUSH || type == CMD_OH_UNIF || type == CMD_OH_MARK || type == CMD_CLEAR ||
           type == CMD_FRAME_END || type == CMD_SEGMENT_END;
}

static void* rec_put(u16 type, u32 size) {
    fin_if_pending(); /* gxlatefence: the new record is prepared before its first command */
    Record* r = &s_rec[s_cur];
    u32 need = (u32)sizeof(CmdHead) + ((size + 3u) & ~3u);
    if (s_onehop == 1 && type != CMD_OH_WORDS) {
        oh_close(); /* the words so far go before this command */
        r = &s_rec[s_cur];
    }
    /* keep room for the end marker; a full record is drawn as a segment */
    if (type != CMD_SEGMENT_END && type != CMD_FRAME_END && type != CMD_OH_WORDS && r->used + need + 64 > RECORD_BYTES) {
        flush_segment();
        r = &s_rec[s_cur];
    }
    if (r->used + need > RECORD_BYTES) {
        static int warned;
        if (!warned) {
            warned = 1;
            PLOG_E("gpu: frame record full (%u bytes): later commands this frame are dropped", RECORD_BYTES);
        }
        return NULL;
    }
    CmdHead* h = (CmdHead*)(r->data + r->used);
    h->type = type;
    h->size = (u16)(need - sizeof(CmdHead));
    r->used += need;
    r->nn |= (u8)!cmd_native(type); /* gpukick: this record is not a native frame (a streamed record is drawn again whole) */
    s_last_draw = NULL; /* plat_gpu_draw sets it again for a draw */
    s_last_vdraw = NULL;
    s_last_vdrawp = NULL;
    return h + 1;
}

static volatile u32 s_apt_hold;
static volatile int s_apt_parked, s_apt_discard, s_apt_off;

/* Crash screen or exit (gpu_abort, plat_gpu_exit_release): the GPU is no longer the render thread's. It parks at
 * the next point where it would hand work to the GPU (before C3D_FrameEnd, after a queue wait returns) instead of
 * going on: gpu_abort unbinds the GX queue, and a C3D_FrameEnd after that sent its list and display transfer
 * straight to GSP, past the queue, while the crash screen and the exit used the GPU (console #964: the watchdog
 * report came while the render thread was still in a gpudump write; its C3D_FrameEnd ran after gpu_abort). */
static volatile int s_dead, s_dead_parked;
static void dead_park(void) {
    if (!__atomic_load_n(&s_dead, __ATOMIC_ACQUIRE)) {
        return;
    }
    __atomic_store_n(&s_dead_parked, 1, __ATOMIC_RELEASE);
    for (;;) {
        if (__atomic_load_n(&s_render_quit, __ATOMIC_ACQUIRE) && s_thread != NULL && threadGetCurrent() == s_thread) {
            plat_threadreg_ending(); /* the exit path: the render thread leaves instead of parking */
            threadExit(0);
        }
        svcSleepThread(50000000LL);
    }
}

static void wait_idle(void) {
    u64 t0 = svcGetSystemTick();
    int logged = 0;
    u64 next_reset = t0 + 5ull * SYSCLOCK_ARM11 / 2;
    while (__atomic_load_n(&s_busy, __ATOMIC_ACQUIRE)) {
        if (__atomic_load_n(&plat_gpu_closed, __ATOMIC_ACQUIRE)) {
            break; /* the exit closed the GPU: nothing more is submitted, nothing is waited for */
        }
        /* Waits as long as the render thread works (a frame cannot be abandoned), but a render thread that does
         * not finish in 2.5 s is waiting for a hung GPU (C3D_FrameBegin or a transfer): reset the GPU, and again
         * every 2 s until the limit in gpu_reset_try. Not while the app is suspended or asleep.
         * s_done is sticky: cleared here, then s_busy is read again (the render thread clears s_busy before it
         * signals). Before this clear the event stayed set after the first record: the wait returned at once,
         * the loop spun on s_busy and the timeout branch below never ran (console #964: no "waited 2 s" line
         * while the render thread spent over 10 s in a gpudump write). */
        LightEvent_Clear(&s_done);
        if (!__atomic_load_n(&s_busy, __ATOMIC_ACQUIRE)) {
            break;
        }
        if (LightEvent_WaitTimeout(&s_done, 1000000000LL) != 0) {
            u64 now = svcGetSystemTick();
            if (!logged && now - t0 > 2ull * SYSCLOCK_ARM11) {
                logged = 1;
                PLOG_W("gpu: the game thread has waited 2 s for the render thread (hold %u, parked %d, vblank %lu): %s",
                       (unsigned)s_apt_hold, s_apt_parked, (unsigned long)plat_vblank_count(), plat_gpu_phase_line());
            }
            /* phase 1 only: see gpu_reset_try (a render thread busy with CPU or card work is not a GPU hang) */
            if ((s64)(now - next_reset) >= 0 && !__atomic_load_n(&s_apt_hold, __ATOMIC_ACQUIRE) &&
                !__atomic_load_n(&s_apt_parked, __ATOMIC_ACQUIRE) && s_rphase == 1 && !s_dead /* as in gpu_fence_wait */) {
                next_reset = now + 2ull * SYSCLOCK_ARM11;
                __atomic_store_n(&s_fence_overdue, 1, __ATOMIC_RELEASE);
                plat_wd_hold(1); /* the dump's SD writes (see gpu_fence_wait) */
                plat_gpudump_hang(s_rseq, __atomic_load_n(&s_gpu_done_seq, __ATOMIC_ACQUIRE), s_frame_counter,
                                  plat_gpu_phase_line());
                hangloc_report();
                plat_wd_hold(0);
                gpu_reset_try("render thread stuck");
            }
        }
    }
    __atomic_store_n(&s_fence_overdue, 0, __ATOMIC_RELEASE);
}

static void render_record(Record* r);
static void flkeye_frame(u32 present, u32 seq);
static void fk_queue(u32 seq, int old);
static u32 s_flkeye; /* switch flkeye=N (Debug only): presented frames between log lines, 0: off */
static void gpu_reset_apply(void);
static int gpu_reset_pending(void);

static void stream_flush_dirty(void);
static void stream_take_dirty(Record* r);

static void shot_attach(Record* r);

/* Game thread: ticks submit() waits for the render thread (wait_idle) and for the GPU (gpu_fence_wait), and the sum of
 * the GPU's drawing time over the presented frames (render thread); cumulative, read by plat_gpu_stats. */
static u64 s_sub_idle_t, s_sub_fence_t;
static volatile u64 s_gpu_sum_t; /* microseconds */
static volatile u32 s_gpu_sum_n;

static void submit(int present) {
    if (__atomic_load_n(&plat_gpu_closed, __ATOMIC_ACQUIRE)) {
        return; /* the exit closed the GPU (E4): a record is not handed to the render thread any more */
    }
    fin_if_pending(); /* (cannot happen: the deferred step ends in the same frame end) */
    Record* r = &s_rec[s_cur];
    r->present = present;
    shot_attach(r);
    r->seq = ++s_submit_seq;
    r->frame = s_frame_counter;
    if (r->kseq != 0 && r->kseq != r->seq) {
        s_kst.badseq++; /* gpukick: cannot happen (one thread writes records) */
    }
    stream_take_dirty(r); /* the streams this record draws: the render thread flushes them */
    u64 ti = svcGetSystemTick();
    wait_idle(); /* the render thread finished the previous record */
    s_sub_idle_t += svcGetSystemTick() - ti;
    if (s_threaded) {
        /* hand over the record explicitly: s_cur flips below, and the render
         * thread reading it too early replayed the record being refilled */
        s_render_idx = s_cur;
        __atomic_store_n(&s_busy, 1, __ATOMIC_RELEASE);
        LightEvent_Signal(&s_submit);
    } else {
        render_record(r);
    }
    s_cur ^= 1;
    s_rec[s_cur].st_on = stereo_master(); /* a change of the master flag starts with this record, never inside one */
    if (s_fin_defer && present) {
        s_fin_pending = 1; /* the frame end's tail finishes it: plat_gpu_frame_finish */
        s_fin_t0 = svcGetSystemTick();
        return;
    }
    submit_finish();
}

/* The second step of submit: the record refilled next is finished on the GPU, then it is prepared for its writer. */
static void submit_finish(void) {
    if (s_gpu_fence && s_rec[s_cur].seq != 0) {
        u64 tf = svcGetSystemTick();
        gpu_fence_wait(s_rec[s_cur].seq); /* the record refilled next is finished on the GPU */
        s_sub_fence_t += svcGetSystemTick() - tf;
    }
    if (s_onehop) {
        if (s_chunk == 2 || s_immfl == 2) {
            ck_verify(&s_rec[s_cur]); /* before the import: it reads the record's captures */
        }
        if (s_gxstereo == 4) {
            st_verify(&s_rec[s_cur]); /* before the import: it reads the record's captures */
        }
        oh_import(&s_rec[s_cur]); /* the render thread is done with it: its captured words go into the tables */
    }
    s_rec[s_cur].used = 0;
    s_rec[s_cur].nverts = 0;
    s_rec[s_cur].nidx = 0;
    s_rec[s_cur].kick_used = 0;
    s_rec[s_cur].kick_nv = s_rec[s_cur].kick_ni = s_rec[s_cur].kick_nd = s_rec[s_cur].kick_now = 0;
    s_rec[s_cur].kseq = 0;
    s_rec[s_cur].kick_words = s_rec[s_cur].kick_n = 0;
    s_rec[s_cur].kick_decl = 0;
    s_rec[s_cur].kick_final = 0;
    s_rec[s_cur].kick_commit = 0;
    s_rec[s_cur].nn = 0;
    s_rec[s_cur].clr_full = 0;
    s_last_draw = NULL;
    s_last_vdraw = NULL;
    s_last_vdrawp = NULL;
    s_last_vconst_valid = 0;
    s_last_vlight_id = 0;
    s_last_alloc = NULL;
    memset(&s_last_state, 0xFF, sizeof(s_last_state));
    s_last_state_valid = 0;
    s_last_fog_hash = 0;
    s_last_fog_id = 0;
    if (s_onehop) {
        oh_record_start();
    }
}

/* The record is full mid-frame: hand it to the render thread as a segment
 * (drawn, not presented) and go on in the other one, with the current GX
 * state put back at its start. */
static void end_segment(void) {
    /* The replay skips draws until a record's first state command, so the
     * state in force goes at the start of the next record too. */
    PlatGpuState keep = s_last_state;
    int have_state = s_last_state_valid;
    PlatGpuVshConst keep_v = s_last_vconst;
    u32 keep_vid = s_last_vconst_id;
    int have_v = s_last_vconst_valid;
    u32 keep_lid = s_last_vlight_id;
    if (s_onehop) {
        s_ol_pre += s_rec[s_cur].now;
        oh_record_end(0);
    }
    rec_put(CMD_SEGMENT_END, 0);
    submit(0);
    if (keep_lid != 0) {
        plat_gpu_vsh_light(&s_last_vlight, keep_lid);
    }
    if (have_state) {
        plat_gpu_set_state(&keep);
    }
    if (have_v) {
        plat_gpu_vsh_const(&keep_v, keep_vid);
    }
}

static u32 s_ar_peak, s_ar_maxdraw, s_ar_frame, s_ar_framepk, s_ar_flush;
static void flush_segment(void) {
    s_ar_flush++;
    end_segment();
    s_stats_frame.segments++;
}

/* Debug counters (plat_gpu_arena_log): the peak of one record's vertices, the largest single draw, the sum of a frame's
 * vertices over all its records, and the segment flushes (arena or record full) since the last log. */

PlatGpuVertex* plat_gpu_alloc_vertices(uint32_t count) {
    fin_if_pending();
    Record* r = &s_rec[s_cur];
    if (count > ARENA_VERTICES) {
        PLOG_E("gpu: a draw of %lu vertices is larger than the vertex arena", (unsigned long)count);
        return NULL;
    }
    /* the draw command these vertices get must go into the same record:
     * room for it is made here, so plat_gpu_draw never starts a segment */
    if (r->nverts + count > ARENA_VERTICES || r->used + sizeof(CmdHead) + 8 + 64 > RECORD_BYTES) {
        flush_segment();
        r = &s_rec[s_cur];
    }
    if (s_onehop) {
        oh_need_room(0, 0); /* and for what gxonehop puts before the draw (a state, a stereo mark) */
        r = &s_rec[s_cur];
        if (r->nverts + count > ARENA_VERTICES) {
            return NULL; /* cannot happen: a segment flush leaves an empty arena */
        }
    }
    PlatGpuVertex* v = r->verts + r->nverts;
    r->nverts += count;
    s_last_alloc = v;
    s_ar_frame += count;
    if (r->nverts > s_ar_peak) {
        s_ar_peak = r->nverts;
    }
    if (count > s_ar_maxdraw) {
        s_ar_maxdraw = count;
    }
    return v;
}

static u32 fog_hash(const PlatGpuState* st) {
    u32 h = 2166136261u ^ st->fog_enable ^ st->fog_color;
    const u8* p = (const u8*)st->fog_lut;
    for (size_t i = 0; i < sizeof(st->fog_lut); i += 4) {
        h = (h ^ (p[i] | p[i + 1] << 8 | p[i + 2] << 16 | (u32)p[i + 3] << 24)) * 16777619u;
    }
    return h | 1u;
}

static int s_state_delta = 1; /* switch gxstatedelta (default 1): CMD_STATE_DELTA records */
static PlatGpuState s_rstate; /* render thread: the state the record's last CMD_STATE and deltas give */

void plat_gpu_set_state(const PlatGpuState* state) {
    if (state->fog_enable) {
        /* the front end's LUT id when it gives one (no hashing), else a hash of the LUT */
        u32 id = state->fog_lut_id;
        u32 h = id != 0 ? 0 : fog_hash(state);
        if (id != 0 ? id != s_last_fog_id : h != s_last_fog_hash) {
            if (s_onehop == 1) {
                oh_fog(state->fog_lut);
                s_last_fog_hash = h;
                s_last_fog_id = id;
            } else {
                float* lut = rec_put(CMD_FOG, sizeof(state->fog_lut) + 8);
                if (lut != NULL) {
                    memcpy(lut, state->fog_lut, sizeof(state->fog_lut));
                    s_last_fog_hash = h;
                    s_last_fog_id = id;
                    if (s_onehop) {
                        oh_fog(state->fog_lut);
                    }
                }
            }
        }
    }
    /* compare everything except the LUT and its id */
    size_t cmp = offsetof(PlatGpuState, fog_lut_id);
    if (memcmp(&s_last_state, state, cmp) == 0 &&
        memcmp((const u8*)&s_last_state + offsetof(PlatGpuState, scissor_x0),
               (const u8*)state + offsetof(PlatGpuState, scissor_x0),
               sizeof(PlatGpuState) - offsetof(PlatGpuState, scissor_x0)) == 0) {
        return;
    }
    if (s_onehop == 1) {
        /* the words send it at the next shader draw; a clear, copy or CPU draw gets it as a CMD_STATE */
        oh_event();
        s_last_state = *state;
        s_last_state_valid = 1;
        s_oh_state_pending = 1;
        s_stats_frame.state_changes++;
        return;
    }
    if (s_onehop) {
        s_oh_state_pending = 1; /* gxonehop=2: the replay's CMD_STATE or delta below */
    }
    if (s_last_state_valid && s_state_delta) {
        /* the words that changed since the last state of this record (gxstatedelta): most states differ from
         * the one before in a few words of their ~700 bytes */
        const u32* a = (const u32*)&s_last_state;
        const u32* b = (const u32*)state;
        u32 n = 0;
        const u32 nw = (u32)(sizeof(PlatGpuState) / 4);
        for (u32 i = 0; i < nw && n * 2 + 1 < nw / 2; i++) {
            n += a[i] != b[i];
        }
        if (n * 2 + 1 < nw / 2) {
            u32* d = rec_put(CMD_STATE_DELTA, 4 + n * 8);
            if (d != NULL) {
                d[0] = n;
                u32 k = 1;
                for (u32 i = 0; i < nw; i++) {
                    if (a[i] != b[i]) {
                        d[k++] = i;
                        d[k++] = b[i];
                    }
                }
                s_last_state = *state;
                s_stats_frame.state_changes++;
            }
            return;
        }
    }
    PlatGpuState* dst = rec_put(CMD_STATE, sizeof(PlatGpuState));
    if (dst != NULL) {
        *dst = *state;
        s_last_state = *state;
        s_last_state_valid = 1;
        s_stats_frame.state_changes++;
    }
}

/* The front end's switch gxdirty: the words outside `regions` are the ones of the last state it gave, so only the
 * regions' words are compared. The record gets what plat_gpu_set_state would put there (the same delta, in the same
 * word order, or the same full state). */
void plat_gpu_set_state_dirty(const PlatGpuState* state, uint32_t regions) {
    if (s_one) {
        memset(s_one_cur, 0, sizeof(s_one_cur)); /* gxone: a state without ids; its classes are encoded from it */
    }
    if (!s_last_state_valid || !s_state_delta) {
        plat_gpu_set_state(state);
        return;
    }
    enum { NW = sizeof(PlatGpuState) / 4 };
    static const u16 k_range[4][2] = {
        {0, offsetof(PlatGpuState, tex) / 4},
        {offsetof(PlatGpuState, tex) / 4, offsetof(PlatGpuState, alpha_test_enable) / 4},
        {offsetof(PlatGpuState, alpha_test_enable) / 4, offsetof(PlatGpuState, fog_lut_id) / 4},
        {offsetof(PlatGpuState, scissor_x0) / 4, NW},
    };
    _Static_assert(offsetof(PlatGpuState, tex) % 4 == 0 && offsetof(PlatGpuState, alpha_test_enable) % 4 == 0 &&
                       offsetof(PlatGpuState, fog_lut_id) % 4 == 0 && offsetof(PlatGpuState, scissor_x0) % 4 == 0,
                   "state regions are word ranges");
    if ((regions & PLAT_GPU_R_PIX) && state->fog_enable) {
        u32 id = state->fog_lut_id;
        u32 h = id != 0 ? 0 : fog_hash(state);
        if (id != 0 ? id != s_last_fog_id : h != s_last_fog_hash) {
            if (s_onehop == 1) {
                oh_fog(state->fog_lut);
                s_last_fog_hash = h;
                s_last_fog_id = id;
            } else {
                float* lut = rec_put(CMD_FOG, sizeof(state->fog_lut) + 8);
                if (lut != NULL) {
                    memcpy(lut, state->fog_lut, sizeof(state->fog_lut));
                    s_last_fog_hash = h;
                    s_last_fog_id = id;
                    if (s_onehop) {
                        oh_fog(state->fog_lut);
                    }
                }
            }
        }
    }
    u32* a = (u32*)&s_last_state;
    const u32* b = (const u32*)state;
    u16 idx[NW];
    u32 n = 0;
    for (u32 r = 0; r < 4; r++) {
        if (regions & (1u << r)) {
            for (u32 i = k_range[r][0]; i < k_range[r][1]; i++) {
                if (a[i] != b[i]) {
                    idx[n++] = (u16)i;
                }
            }
        }
    }
    if ((regions & PLAT_GPU_R_PIX) && state->fog_enable &&
        (state->fog_lut_id == 0 || state->fog_lut_id != s_last_state.fog_lut_id)) {
        /* the LUT words are not compared, but s_last_state carries them (end_segment gives it again). They are read
         * only with fog_enable (end_segment's set_state), and a nonzero id names the LUT's contents, so the copy is
         * made only for an enabled state whose LUT is not the kept one. */
        memcpy(&s_last_state.fog_lut_id, &state->fog_lut_id,
               offsetof(PlatGpuState, scissor_x0) - offsetof(PlatGpuState, fog_lut_id));
    }
    if (n == 0) {
        return;
    }
    if (s_onehop) {
        s_oh_state_pending = 1;
    }
    if (s_onehop == 1) {
        oh_event();
        for (u32 k = 0; k < n; k++) {
            a[idx[k]] = b[idx[k]];
        }
        s_stats_frame.state_changes++;
        return;
    }
    if (n * 2 + 1 < NW / 2) {
        u32* d = rec_put(CMD_STATE_DELTA, 4 + n * 8);
        if (d == NULL) {
            memset(&s_last_state, 0xFF, sizeof(s_last_state)); /* the record is full: the next state is whole */
            s_last_state_valid = 0;
            return;
        }
        d[0] = n;
        for (u32 k = 0; k < n; k++) {
            u32 i = idx[k];
            d[1 + 2 * k] = i;
            d[2 + 2 * k] = b[i];
            a[i] = b[i];
        }
        s_stats_frame.state_changes++;
        return;
    }
    PlatGpuState* dst = rec_put(CMD_STATE, sizeof(PlatGpuState));
    if (dst != NULL) {
        *dst = *state;
        s_last_state = *state;
        s_stats_frame.state_changes++;
    } else {
        memset(&s_last_state, 0xFF, sizeof(s_last_state)); /* the record is full: the next state is whole */
        s_last_state_valid = 0;
    }
}

void plat_gpu_draw(const PlatGpuVertex* vertices, uint32_t count) {
    Record* r = &s_rec[s_cur];
    if (s_merge && vertices != NULL && vertices == s_last_alloc &&
        (u32)(vertices - r->verts) + count <= r->nverts) {
        /* the last block allocated: give back what the draw did not use
         * (culled triangles), so the next block follows this draw directly */
        r->nverts = (u32)(vertices - r->verts) + count;
    }
    s_last_alloc = NULL;
    if (vertices == NULL || count == 0) {
        return;
    }
    u32 first = (u32)(vertices - r->verts);
    s_stats_frame.calls++;
    bw_note();
    if (s_merge && s_last_draw != NULL && s_last_draw[0] + (s_last_draw[1] & ~CMD_DRAW_DROP) == first &&
        (s_last_draw[1] & ~CMD_DRAW_DROP) % 3 == 0) {
        /* same state, no command since, contiguous triangles: one draw */
        s_last_draw[1] += count;
        s_stats_frame.vertices += count;
        return;
    }
    /* the replay takes the citro3d path for it when the record has a state */
    int what = s_last_state_valid && count >= 3 ? OHC_DRAW : OHC_DRAW0;
    if (s_onehop) {
        oh_c3d_cmd(what); /* the stereo class of this draw; gxonehop=1: the state as a CMD_STATE */
    }
    u32* d = rec_put(CMD_DRAW, 8);
    if (d != NULL) {
        d[0] = first;
        d[1] = count;
        s_last_draw = d;
        s_stats_frame.draws++;
        s_stats_frame.vertices += count;
        if (s_onehop) {
            oh_after_c3d(what);
            if (s_onehop == 1 && what == OHC_DRAW && !oh_cpu_draw_keep()) {
                d[1] |= CMD_DRAW_DROP;
            }
            s_last_draw = d; /* oh_after_c3d forgets it with the shader draw */
        }
    }
}

/* ---- Shader path: streams and draws (game thread) ---- */

/* The caller holds s_stream_lock. */
static void stream_reap_locked(int all) {
    u32 k = 0;
    for (u32 i = 0; i < s_stream_npending; i++) {
        if (all || s_frame_counter >= s_stream_pending[i].frame) {
            __atomic_fetch_sub(&s_stream_bytes, (u32)linearGetSize(s_stream_pending[i].p), __ATOMIC_RELAXED);
            linearFree(s_stream_pending[i].p);
        } else {
            s_stream_pending[k++] = s_stream_pending[i];
        }
    }
    __atomic_store_n(&s_stream_npending, k, __ATOMIC_RELAXED);
}

static void stream_reap(int all) {
    if (__atomic_load_n(&s_stream_npending, __ATOMIC_RELAXED) == 0) {
        return; /* nothing held (the usual case: gx_vsh frees through plat_gpu_stream_free_now): no lock */
    }
    LightLock_Lock(&s_stream_lock);
    stream_reap_locked(all);
    LightLock_Unlock(&s_stream_lock);
}

void plat_gpu_pad_tail(void* p, uint32_t bytes) {
    u32 end = PLAT_GPU_PADDED(bytes);
    memset((u8*)p + bytes, 0, end - bytes);
    plat_gpu_clean((u8*)p + bytes, end - bytes);
}

/* Switch linfail=N (Debug mode only; default 0; TEMPORARY, docs/PORT_3DS_SWITCHES.md): every Nth linear allocation of
 * plat_gpu_stream_alloc, the texture creators and the copy target fails as if memory were out. kind: 0 stream, 1 texture,
 * 2 copy target. Logged once per kind. */
static int plat_linfail(int kind) {
    static int s_n = -1;
    static u32 s_cnt;
    static u8 s_logged[3];
    if (s_n < 0) {
        s_n = plat_switch_int("linfail", 0);
        if (s_n < 0) {
            s_n = 0;
        }
    }
    if (s_n == 0 || (__atomic_add_fetch(&s_cnt, 1, __ATOMIC_RELAXED) % (u32)s_n) != 0) {
        return 0;
    }
    if (!__atomic_exchange_n(&s_logged[kind], 1, __ATOMIC_RELAXED)) {
        static const char* const names[3] = {"stream", "texture", "copy target"};
        PLOG_W("linfail=%d: failing %s allocations (logged once)", s_n, names[kind]);
    }
    return 1;
}

void* plat_gpu_stream_alloc(uint32_t bytes) {
    /* any thread: s_stream_lock (reap), the linear heap's lock (port_linstat.c); gxsplit=1 calls it from the game thread
     * (dlcache streams) and gxback (immediate chunks) */
    stream_reap(0);
    if (plat_linfail(0)) {
        return NULL;
    }
    void* p = linearMemAlign(PLAT_GPU_PADDED(bytes), 16);
    if (p != NULL) {
        __atomic_fetch_add(&s_stream_bytes, (u32)linearGetSize(p), __ATOMIC_RELAXED);
        plat_gpu_pad_tail(p, bytes);
        plat_gpu_stream_uncommit(p, (u32)linearGetSize(p));
    }
    return p;
}

/* ---- Cache cleaning before GPU reads (switches gpustore, gpuclean; default 0) ----
 * Console 2026-11-30 (docs/console_pulls/20261130_qtmbench): svcStoreProcessDataCache (write-back only, the lines
 * stay valid) takes 12-25 us for 4 KB to 2 MB; GSPGPU_FlushDataCache (an IPC to GSP that also invalidates) 46 us to
 * 2.9 ms. The outer (L2) cache is write-through, so a store has only the L1 to write back.
 *  - gpustore=1: every per-frame or per-upload clean of a buffer the CPU wrote and the GPU only reads is a store
 *    (plat_gpu_clean). Where the CPU reads GPU output the invalidates stay as they are.
 *  - gpuclean=1 (implies gpustore=1): C3D_FrameEnd(0) flushes the whole linear heap through GSP before every record
 *    (citro3d 1.7.1, disassembly: GSPGPU_FlushDataCache(__ctru_linear_heap, __ctru_linear_heap_size) unless the
 *    flags have GX_CMDLIST_FLUSH). Instead, one store of the linear heap, then C3D_FrameEnd(GX_CMDLIST_FLUSH) (GSP
 *    flushes only the last command list). The record's own cleans of linear buffers are then skipped (the heap store
 *    covers them); buffers outside the heap (QTM placements) keep theirs.
 * Needs the SVCs 0x52-0x54 in the ExHeader (port3ds/rsf/ttyd.rsf). Set once in plat_gpu_init. */
static int s_gpustore, s_gpuclean;
static int s_peekinval; /* switch peekinval (default 0): plat_gpu_peek_argb invalidates the pixel's line first */
extern u32 __ctru_linear_heap, __ctru_linear_heap_size;

void plat_gpu_clean(const void* p, uint32_t bytes) {
    if (s_gpustore) {
        svcStoreProcessDataCache(CUR_PROCESS_HANDLE, (u32)p, bytes);
    } else {
        /* svcFlushProcessDataCache (SVC 0x54, in the ExHeader): write-back plus invalidate, no GSP IPC */
        svcFlushProcessDataCache(CUR_PROCESS_HANDLE, (u32)p, bytes);
    }
}

/* 1 when [p, p + bytes) lies in the linear heap (gpuclean's store covers it). */
static inline int in_linear_heap(const void* p, u32 bytes) {
    u32 a = (u32)p;
    return a >= __ctru_linear_heap && a - __ctru_linear_heap + bytes <= __ctru_linear_heap_size;
}

/* A texture the CPU filled (C3D_TexFlush's range: every level). */
static void tex_clean(C3D_Tex* tex) {
    plat_gpu_clean(tex->data, C3D_TexCalcTotalSize(tex->size, tex->maxLevel));
}

/* Census of what a record still sends through citro3d (docs/PORT_3DS_60FPS_PATH.md, item 2.2): counted on the render
 * thread, printed with the gxdirect stats line (gxthreadstats=N), cleared with it. */
static struct {
    u32 records, drains, begins, ends;                    /* records replayed, mid-frame drains, C3D_FrameBegin / End calls */
    u32 clears, copies, copy_passes, splits, tcopies;     /* CMD_CLEAR, CMD_COPY, copy_pass, C3D_FrameSplit, GX_TextureCopy */
    u32 cpu_draws, presents, warps, repath, leaves;       /* CMD_DRAW, present(), stereo_warp, C3D_PATH state re-send, vsh leave */
    u32 fl[6];                                            /* c3d_flush that ran, by site */
} s_cen;
static u32 s_cen_site;

static u64 s_clean_ticks; /* gpuclean: ticks in the heap stores since the last stats line (render thread) */
static u32 s_clean_n;

/* C3D_FrameEnd for the renderer: gpuclean's heap store, or citro3d's own whole-heap flush. */
static void frame_end(void) {
    dead_park(); /* after gpu_abort nothing more goes to the GPU */
    if (s_gpuclean) {
        u64 t0 = svcGetSystemTick();
        svcStoreProcessDataCache(CUR_PROCESS_HANDLE, __ctru_linear_heap, __ctru_linear_heap_size);
        s_clean_ticks += svcGetSystemTick() - t0;
        s_clean_n++;
        C3D_FrameEnd(GX_CMDLIST_FLUSH);
    } else {
        C3D_FrameEnd(0);
    }
    s_cen.ends++;
}

/* Written streams are flushed from the CPU cache once, before the record
 * that may draw them goes to the render thread (a flush per draw cost more
 * than the draw). Adjacent ranges merge. */
#define DIRTY_MAX 32
static struct {
    uintptr_t lo, hi;
} s_dirty[DIRTY_MAX];
static u32 s_ndirty;

static void stream_flush_dirty(void) {
    for (u32 i = 0; i < s_ndirty; i++) {
        const void* p = (const void*)s_dirty[i].lo;
        u32 n = (u32)(s_dirty[i].hi - s_dirty[i].lo);
        if (!s_gpuclean || !in_linear_heap(p, n)) { /* gpuclean: the heap store at the record's end covers it */
            plat_gpu_clean(p, n);
        }
    }
    s_ndirty = 0;
}

/* Switch gxflushrender (default 1): the record's stream flushes are made by the render thread before it replays
 * the record; 0 flushes on the recording thread at submit, as before. */
static int s_flush_on_render = 1;

/* gxsplit=1: the game thread commits ranges too (dlcache stream builds and batch index copies), the record writer
 * takes them: both under this lock (rare and short; an uncontended LightLock is no system call). */
static LightLock s_dirty_lock = 1;

static void stream_take_dirty(Record* r) {
    if (!r->kick_commit) {
        r->ndirty = 0; /* gpukick: the pieces handed over before keep their ranges (the render thread cleans the rest) */
    }
    LightLock_Lock(&s_dirty_lock);
    if (!s_flush_on_render || !s_threaded || r->ndirty + s_ndirty > 32u) {
        stream_flush_dirty(); /* (no room for the ranges in the record: cleaned here) */
        LightLock_Unlock(&s_dirty_lock);
        return;
    }
    memcpy(r->dirty + r->ndirty, s_dirty, s_ndirty * sizeof(s_dirty[0]));
    r->ndirty += s_ndirty;
    s_ndirty = 0;
    LightLock_Unlock(&s_dirty_lock);
}

/* Any thread (s_dirty_lock; gxsplit=1 commits from the game thread and from gxback). */
/* ---- Flicker detectors (Debug mode only; plat_debug() is a constant test when off) ----
 * Stray triangles for one frame (owner, console, SP default, gor_01 / pik_00). Checks of a shader-path draw, one draw
 * in four, made on the recording thread at plat_gpu_vsh_draw:
 *  - index range: the largest index of the draw must lie inside the stream's linear block (linearGetSize of the
 *    stream base), else the GPU reads the next block's vertices (garbage triangles);
 *  - commit coverage: the first and the last vertex the draw uses must lie in 32-byte lines that
 *    plat_gpu_stream_commit marked since their range was handed out (plat_gpu_stream_uncommit), else the CPU wrote
 *    (or never wrote) vertex data that no flush range covers. One bit per line of the linear heap, allocated on first use;
 *  - draw skip: a shader draw whose index array lies below the attribute buffer base is dropped without a trace by
 *    oh_draw (its offset would be negative). Reported at the drop.
 * The first 3 errors of each (then every 1024th) go to the log; the gxstats line of gx_vsh.c prints the counters. */
static u32* s_fl_lines;
static u32 s_fl_draws, s_fl_chk[2], s_fl_bad[3]; /* chk: [0] index range, [1] commit coverage; bad: those and [2] draw skip */
/* under s_dirty_lock. set: every line the range touches; clear: only the lines wholly inside it (a shared edge line stays). */
static void fl_mark(const void* p, u32 bytes, int set) {
    if (s_fl_lines == NULL) {
        if (!set || __ctru_linear_heap_size == 0) {
            return;
        }
        s_fl_lines = calloc(((__ctru_linear_heap_size >> 5) + 31u) / 32u, 4);
        if (s_fl_lines == NULL) {
            return;
        }
    }
    if (bytes == 0 || !in_linear_heap(p, bytes)) {
        return;
    }
    u32 lo = (u32)p - __ctru_linear_heap, hi = lo + bytes;
    u32 a = set ? lo >> 5 : (lo + 31u) >> 5, b = set ? (hi + 31u) >> 5 : hi >> 5;
    for (u32 l = a; l < b; l++) {
        if (set) {
            s_fl_lines[l >> 5] |= 1u << (l & 31);
        } else {
            s_fl_lines[l >> 5] &= ~(1u << (l & 31));
        }
    }
}
void plat_gpu_stream_uncommit(const void* p, uint32_t bytes) {
    if (!plat_debug()) {
        return;
    }
    LightLock_Lock(&s_dirty_lock);
    fl_mark(p, bytes, 0);
    LightLock_Unlock(&s_dirty_lock);
}
static int fl_committed(const void* p) { /* under s_dirty_lock */
    u32 l = ((u32)p - __ctru_linear_heap) >> 5;
    return s_fl_lines != NULL && (s_fl_lines[l >> 5] >> (l & 31) & 1u) != 0;
}
static void fl_report(int k, const char* what, u32 a, u32 b, u32 c) {
    u32 n = __atomic_add_fetch(&s_fl_bad[k], 1, __ATOMIC_RELAXED);
    if (n <= 3 || (n & 1023u) == 0) {
        PLOG_E("%s: %lu %lu %lu (record %lu, event #%lu)", what, (unsigned long)a, (unsigned long)b, (unsigned long)c,
               (unsigned long)(plat_gpu_submit_seq() + 1u), (unsigned long)n);
    }
}
static void fl_draw_check(const void* stream, u32 layout, const u16* idx, u32 nidx) {
    u32 stride = PLAT_VSH_STRIDE(layout), vmin = 0xFFFFu, vmax = 0;
    if ((s_fl_draws++ & 3u) != 0 || stride == 0 || nidx == 0 || !in_linear_heap(stream, 1)) {
        return;
    }
    for (u32 i = 0; i < nidx; i++) {
        u32 v = idx[i];
        vmin = v < vmin ? v : vmin;
        vmax = v > vmax ? v : vmax;
    }
    s_fl_chk[0]++;
    u32 size = (u32)linearGetSize((void*)stream);
    if ((vmax + 1u) * stride > size) {
        fl_report(0, "flicker detector: index range: draw uses a vertex beyond its stream block (max index, stride, vertices in block)",
                  vmax, stride, size / stride);
        return;
    }
    s_fl_chk[1]++;
    const u8* a = (const u8*)stream + vmin * stride;
    const u8* z = (const u8*)stream + (vmax + 1u) * stride - 1u;
    LightLock_Lock(&s_dirty_lock);
    int ok = fl_committed(a) && fl_committed(z);
    LightLock_Unlock(&s_dirty_lock);
    if (!ok) {
        fl_report(1, "flicker detector: commit coverage: draw reads vertices never committed for a flush (first index, last index, stride)",
                  vmin, vmax, stride);
    }
}
/* gx_vsh.c's gxstats line: index-range checks and bad, commit-coverage checks and bad, dropped draws. */
void plat_gpu_flk_stats(uint32_t out[5]) {
    out[0] = s_fl_chk[0];
    out[1] = s_fl_bad[0];
    out[2] = s_fl_chk[1];
    out[3] = s_fl_bad[1];
    out[4] = s_fl_bad[2];
}

void plat_gpu_stream_commit(const void* p, uint32_t bytes) {
    uintptr_t lo = (uintptr_t)p, hi = lo + bytes;
    LightLock_Lock(&s_dirty_lock);
    if (plat_debug()) {
        fl_mark(p, bytes, 1);
    }
    for (u32 i = 0; i < s_ndirty; i++) {
        if (lo <= s_dirty[i].hi && hi >= s_dirty[i].lo) {
            s_dirty[i].lo = lo < s_dirty[i].lo ? lo : s_dirty[i].lo;
            s_dirty[i].hi = hi > s_dirty[i].hi ? hi : s_dirty[i].hi;
            LightLock_Unlock(&s_dirty_lock);
            return;
        }
    }
    if (s_ndirty == DIRTY_MAX) {
        stream_flush_dirty();
    }
    s_dirty[s_ndirty].lo = lo;
    s_dirty[s_ndirty].hi = hi;
    s_ndirty++;
    LightLock_Unlock(&s_dirty_lock);
}

/* Frees a stream block at once. The caller owns the proof that no frame in flight reads it (gx_vsh.c: the block held
 * no stream for 8 presented frames, and a released range is held for 3 more before it counts as free). */
void plat_gpu_stream_free_now(void* p) {
    PLAT_OWNER("plat_gpu_stream_free_now");
    if (p == NULL) {
        return;
    }
    __atomic_fetch_sub(&s_stream_bytes, (u32)linearGetSize(p), __ATOMIC_RELAXED);
    linearFree(p);
}

void plat_gpu_stream_free(void* p) {
    PLAT_OWNER("plat_gpu_stream_free");
    if (p == NULL) {
        return;
    }
    LightLock_Lock(&s_stream_lock);
    if (s_stream_npending == STREAM_PENDING) {
        /* the queue is full: wait until the render thread is idle, then nothing in flight reads them. The lock stays
         * held across the sync so no entry can arrive that the sync did not cover (the render thread never takes
         * this lock; this path is a full queue, 4096 pending frees, not a frame path). */
        plat_gpu_sync();
        stream_reap_locked(1);
    }
    /* the record being written and the one being rendered may both read it */
    s_stream_pending[s_stream_npending].p = p;
    s_stream_pending[s_stream_npending].frame = s_frame_counter + 3;
    __atomic_store_n(&s_stream_npending, s_stream_npending + 1, __ATOMIC_RELAXED);
    LightLock_Unlock(&s_stream_lock);
}

/* Switch gpufinite (temporary, default 1; with the CPU path's guard in gx_draw.c): shader-path uniforms the PICA
 * cannot take. Clip rows with a NaN, an infinity or |x| >= 2^64 (float24 overflow) become zero rows (w = 0: the
 * clipper drops every vertex, the GameCube draws nothing sensible either); a NaN elsewhere becomes 0. Infinities
 * outside the clip rows stay (the lighting's -1e30 floor is one on purpose). Removed after its console A/B. */
static int s_finite_on = 1;
static u32 s_finite_fixes;
static inline int f_bad(u32 u, u32 min_exp) { return ((u >> 23) & 0xFFu) >= min_exp && (min_exp != 0xFFu || (u & 0x7FFFFFu)); }
static int vsh_words_fix(u32* w, u32 n, u32 min_exp) {
    int bad = 0;
    for (u32 i = 0; i < n; i++) {
        if (f_bad(w[i], min_exp)) {
            w[i] = 0;
            bad = 1;
        }
    }
    return bad;
}
static int vsh_words_bad(const u32* w, u32 n, u32 min_exp) {
    u32 bad = 0;
    for (u32 i = 0; i < n; i++) {
        bad |= (u32)f_bad(w[i], min_exp);
    }
    return (int)bad;
}
static void finite_log(const char* what) {
    if (s_finite_fixes++ == 0) {
        PLOG_W("gpu: %s with a value the PICA cannot take, made safe (game frame %lu; logged once)", what,
               (unsigned long)s_frame_counter);
    }
}

/* Debug tool gxbprof2: a sub-timer around one call (the hooks are the profiler's; off: one load and branch) */
int plat_gpu_p2_on;
uint32_t (*plat_gpu_p2_begin_fn)(void);
void (*plat_gpu_p2_end_fn)(int id, uint32_t t0);
#define P2(id, ...)                                                                                                   \
    do {                                                                                                               \
        const uint32_t p2t_ = __builtin_expect(plat_gpu_p2_on, 0) ? plat_gpu_p2_begin_fn() : 0u;                       \
        __VA_ARGS__;                                                                                                   \
        if (__builtin_expect(plat_gpu_p2_on, 0)) {                                                                     \
            plat_gpu_p2_end_fn(PLAT_GPU_P2_##id, p2t_);                                                                \
        }                                                                                                              \
    } while (0)

void plat_gpu_vsh_const(const PlatGpuVshConst* c, uint32_t id) {
    PlatGpuVshConst fixed;
    enum { REST = (offsetof(PlatGpuVshConst, flags) - offsetof(PlatGpuVshConst, tex)) / 4 };
    int bad_ = 0;
    if (id != 0 && s_last_vconst_valid && id == s_last_vconst_id) {
        return; /* the same block as the last one (a stored bad block has id 0): no scan of its ~464 bytes */
    }
    if (s_finite_on) {
        P2(SCAN, bad_ = vsh_words_bad((const u32*)c->clip, 16, 0xBFu) || vsh_words_bad((const u32*)c->tex, REST, 0xFFu));
    }
    if (bad_) {
        fixed = *c; /* only for a bad block: the scan above reads, the copy is rare */
        int clip_bad = vsh_words_fix((u32*)fixed.clip, 16, 0xBFu);
        if (clip_bad) {
            memset(fixed.clip, 0, sizeof(fixed.clip));
        }
        vsh_words_fix((u32*)fixed.tex, REST, 0xFFu);
        finite_log(clip_bad ? "shader-path clip rows" : "shader-path uniforms");
        c = &fixed;
        id = 0; /* compared by contents */
    }
    if (s_last_vconst_valid && (id != 0 ? id == s_last_vconst_id : memcmp(&s_last_vconst, c, sizeof(*c)) == 0)) {
        return;
    }
    if (s_onehop == 1) {
        s_last_vconst = *c;
        s_last_vconst_id = id;
        s_last_vconst_valid = 1;
        s_stats_frame.vsh_consts++;
        P2(OHCONST, oh_const(c));
        return;
    }
    if (s_onehop) {
        P2(OHCONST, oh_const(c));
    }
    PlatGpuVshConst* d = rec_put(CMD_VSH_CONST, sizeof(*c));
    if (d != NULL) {
        *d = *c;
        s_last_vconst = *c;
        s_last_vconst_id = id;
        s_last_vconst_valid = 1;
        s_stats_frame.vsh_consts++;
    }
}

/* The light block for the following lit shader draws; recorded when its id changed. */
void plat_gpu_vsh_light(const PlatGpuVshLight* l, uint32_t id) {
    if (id != 0 && id == s_last_vlight_id) {
        return;
    }
    PlatGpuVshLight fixed;
    enum { LW = (offsetof(PlatGpuVshLight, count)) / 4, LL = sizeof(l->light) / 4 };
    if (s_finite_on && (vsh_words_bad((const u32*)l, LW, 0xFFu) || vsh_words_bad((const u32*)l->light, LL, 0xFFu))) {
        fixed = *l;
        vsh_words_fix((u32*)&fixed, LW, 0xFFu);
        vsh_words_fix((u32*)fixed.light, LL, 0xFFu);
        finite_log("shader-path light block");
        l = &fixed;
    }
    if (s_onehop == 1) {
        s_last_vlight = *l;
        s_last_vlight_id = id;
        P2(OHLIGHT, oh_light(l));
        return;
    }
    if (s_onehop) {
        P2(OHLIGHT, oh_light(l));
    }
    PlatGpuVshLight* d = rec_put(CMD_VSH_LIGHT, sizeof(*l));
    if (d != NULL) {
        *d = *l;
        s_last_vlight = *l;
        s_last_vlight_id = id;
    }
}

void plat_gpu_vsh_draw(const void* stream, uint32_t layout, uint32_t scales, uint32_t cull, const uint16_t* idx,
                       uint32_t nidx) {
    if (stream == NULL || nidx < 3 || nidx > INDEX_ARENA || PLAT_VSH_STRIDE(layout) == 0) {
        return;
    }
    nidx -= nidx % 3;
    Record* r = &s_rec[s_cur];
    if (r->nidx + nidx > INDEX_ARENA || r->used + sizeof(CmdHead) + sizeof(VshDraw) + 64 > RECORD_BYTES) {
        P2(FLUSH, flush_segment());
        r = &s_rec[s_cur];
    }
    if (s_onehop) {
        P2(ROOM, oh_need_room(0, 0));
        r = &s_rec[s_cur];
    }
    if (!s_last_vconst_valid) {
        return; /* no uniform block in this record (cannot happen: end_segment puts it back) */
    }
    u32 first = r->nidx;
    if (idx != r->idx + first) { /* plat_gpu_vsh_idx_reserve'd indices are in the arena already */
        P2(IDXCPY, memcpy(r->idx + first, idx, nidx * sizeof(u16)));
    }
    if (plat_debug()) {
        fl_draw_check(stream, layout, r->idx + first, nidx);
    }
    r->nidx += nidx;
    s_stats_frame.vsh_calls++;
    s_stats_frame.vsh_indices += nidx;
    bw_note();
    if (s_onehop == 1) {
        /* the merge test of the record below, on what the words hold */
        VshDraw* l = s_last_vdraw;
        int merged = s_merge && l != NULL && l->stream == stream && l->layout == layout && l->scales == scales &&
                     l->cull == cull && s_oh_idx_end == r->idx + first;
        if (!merged) {
            s_stats_frame.vsh_draws++;
        }
        P2(OHDRAW, oh_draw(stream, layout, scales, cull, r->idx + first, nidx, 0, merged));
        return;
    }
    VshDraw* l = s_last_vdraw;
    if (s_merge && l != NULL && l->stream == stream && l->layout == layout && l->scales == scales && l->cull == cull &&
        l->first + l->count == first) {
        l->count += nidx; /* same uniforms, stream and scales, nothing recorded since: one draw */
        if (s_onehop) {
            P2(OHDRAW, oh_draw(stream, layout, scales, cull, r->idx + first, nidx, 0, 1));
        }
        return;
    }
    if (s_onehop) {
        P2(OHDRAW, oh_draw(stream, layout, scales, cull, r->idx + first, nidx, 0, 0));
    }
    VshDraw* d;
    P2(RECPUT, d = rec_put(CMD_VSH_DRAW, sizeof(VshDraw)));
    if (d != NULL) {
        *d = (VshDraw){stream, layout, scales, cull, first, nidx};
        s_last_vdraw = d;
        s_stats_frame.vsh_draws++;
    }
}

/* The linear index ranges DRAWP indices may come from (gxbatch's pool, the stream index segments of gx_vsh.c). */
#define IXPOOL_MAX 80
static struct {
    const u8 *lo, *hi;
} s_ixpool[IXPOOL_MAX];
static u32 s_ixpool_n;
void plat_gpu_set_index_pool(const void* base, uint32_t bytes) {
    if (base == NULL || bytes == 0) {
        return;
    }
    u32 n = s_ixpool_n;
    for (u32 i = 0; i < n; i++) { /* a slot freed by plat_gpu_unset_index_pool: (NULL, NULL) matches nothing */
        if (s_ixpool[i].lo == NULL) {
            __atomic_store_n(&s_ixpool[i].lo, (const u8*)base, __ATOMIC_RELEASE); /* (base, NULL) matches nothing */
            __atomic_store_n(&s_ixpool[i].hi, (const u8*)base + bytes, __ATOMIC_RELEASE);
            return;
        }
    }
    if (n == IXPOOL_MAX) {
        PLOG_E("gpu: index pool ranges full (%d)", IXPOOL_MAX);
        return;
    }
    s_ixpool[n].lo = base;
    s_ixpool[n].hi = (const u8*)base + bytes;
    __atomic_store_n(&s_ixpool_n, n + 1, __ATOMIC_RELEASE);
}
/* The range of a freed index segment leaves the pool: hi first, so a reader on the render thread never sees a
 * range that is only half gone (it loads lo first, with acquire). */
void plat_gpu_unset_index_pool(const void* base) {
    u32 n = __atomic_load_n(&s_ixpool_n, __ATOMIC_ACQUIRE);
    for (u32 i = 0; i < n; i++) {
        if (s_ixpool[i].lo == (const u8*)base) {
            __atomic_store_n(&s_ixpool[i].hi, (const u8*)NULL, __ATOMIC_RELEASE);
            __atomic_store_n(&s_ixpool[i].lo, (const u8*)NULL, __ATOMIC_RELEASE);
            return;
        }
    }
}
/* 1 when [idx, idx + count) lies in one range (or no range is registered: unchecked). */
static int ixpool_ok(const u16* idx, u32 count) {
    u32 n = __atomic_load_n(&s_ixpool_n, __ATOMIC_ACQUIRE);
    if (n == 0) {
        return 1;
    }
    for (u32 i = 0; i < n; i++) {
        const u8* lo = __atomic_load_n(&s_ixpool[i].lo, __ATOMIC_ACQUIRE);
        const u8* hi = __atomic_load_n(&s_ixpool[i].hi, __ATOMIC_ACQUIRE);
        if (lo != NULL && (const u8*)idx >= lo && (const u8*)(idx + count) <= hi) {
            return 1;
        }
    }
    return 0;
}

uint16_t* plat_gpu_vsh_idx_reserve(uint32_t max) {
    Record* r = &s_rec[s_cur];
    if (max > INDEX_ARENA || r->nidx + max > INDEX_ARENA) {
        return NULL; /* plat_gpu_vsh_draw would flush first: the caller writes elsewhere and it copies */
    }
    return r->idx + r->nidx;
}

void plat_gpu_vsh_drawp(const void* stream, uint32_t layout, uint32_t scales, uint32_t cull, const uint16_t* idx,
                        uint32_t nidx, uint32_t calls) {
    nidx -= nidx % 3;
    if (stream == NULL || idx == NULL || nidx < 3 || PLAT_VSH_STRIDE(layout) == 0) {
        return;
    }
    Record* r = &s_rec[s_cur];
    if (r->used + sizeof(CmdHead) + sizeof(VshDrawP) + 64 > RECORD_BYTES) {
        P2(FLUSH, flush_segment());
    }
    if (s_onehop) {
        P2(ROOM, oh_need_room(0, 0));
    }
    if (!s_last_vconst_valid) {
        return; /* no uniform block in this record (cannot happen: end_segment puts it back) */
    }
    s_stats_frame.vsh_calls += calls;
    s_stats_frame.vsh_indices += nidx;
    bw_note();
    if (s_onehop) {
        P2(OHDRAW, oh_draw(stream, layout, scales, cull, idx, nidx, 1, 0));
        if (s_onehop == 1) {
            s_stats_frame.vsh_draws++;
            return;
        }
    }
    VshDrawP* d;
    P2(RECPUT, d = rec_put(CMD_VSH_DRAWP, sizeof(VshDrawP)));
    if (d != NULL) {
        *d = (VshDrawP){stream, layout, scales, cull, idx, nidx};
        s_stats_frame.vsh_draws++;
    }
}

void plat_gpu_vsh_drawl(const void* stream, uint32_t layout, uint32_t scales, uint32_t cull, const uint16_t* idx,
                        uint32_t nidx) {
    nidx -= nidx % 3;
    if (stream == NULL || idx == NULL || nidx < 3 || PLAT_VSH_STRIDE(layout) == 0) {
        return;
    }
    Record* r = &s_rec[s_cur];
    if (r->used + sizeof(CmdHead) + sizeof(VshDrawP) + 64 > RECORD_BYTES) {
        P2(FLUSH, flush_segment());
    }
    if (s_onehop) {
        P2(ROOM, oh_need_room(0, 0));
    }
    if (!s_last_vconst_valid) {
        return; /* no uniform block in this record (cannot happen: end_segment puts it back) */
    }
    s_stats_frame.vsh_calls++;
    s_stats_frame.vsh_indices += nidx;
    bw_note();
    if (s_onehop == 1) {
        VshDraw* l = s_last_vdraw;
        int merged = s_merge && l != NULL && l->stream == stream && l->layout == layout && l->scales == scales &&
                     l->cull == cull && s_oh_idx_end == idx;
        if (!merged) {
            s_stats_frame.vsh_draws++;
        }
        P2(OHDRAW, oh_draw(stream, layout, scales, cull, idx, nidx, 2, merged));
        return;
    }
    VshDrawP* l = s_last_vdrawp;
    if (s_merge && l != NULL && l->stream == stream && l->layout == layout && l->scales == scales && l->cull == cull &&
        l->idx + l->count == idx) {
        l->count += nidx; /* the next range follows in the index memory: one draw */
        if (s_onehop) {
            P2(OHDRAW, oh_draw(stream, layout, scales, cull, idx, nidx, 2, 1));
        }
        return;
    }
    if (s_onehop) {
        P2(OHDRAW, oh_draw(stream, layout, scales, cull, idx, nidx, 2, 0));
    }
    VshDrawP* d;
    P2(RECPUT, d = rec_put(CMD_VSH_DRAWP, sizeof(VshDrawP)));
    if (d != NULL) {
        *d = (VshDrawP){stream, layout, scales, cull, idx, nidx};
        s_last_vdrawp = d;
        s_stats_frame.vsh_draws++;
    }
}

void plat_gpu_clear(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint32_t rgba, uint32_t depth24, int clear_color,
                    int clear_depth) {
    PLAT_OWNER("plat_gpu_clear");
    if (s_onehop) {
        oh_need_room(16, 0);
        oh_c3d_cmd(OHC_CLEAR);
    }
    u32* d = rec_put(CMD_CLEAR, 16);
    if (d != NULL && clear_color && clear_depth && x == 0 && y == 0 && w >= 600 && h >= 440) {
        s_rec[s_cur].clr_full = 1; /* gpukick: a replay of the record from its start is exact */
    }
    if (d != NULL) {
        d[0] = (u32)x | (u32)y << 16;
        d[1] = (u32)w | (u32)h << 16;
        d[2] = rgba;
        d[3] = depth24 | (u32)(clear_color ? 1u : 0u) << 24 | (u32)(clear_depth ? 1u : 0u) << 25;
    }
    if (s_onehop) {
        oh_after_c3d(OHC_CLEAR);
    }
}

void plat_gpu_copy_tex(uint16_t x, uint16_t y, uint16_t w, uint16_t h, int half, uint32_t handle, uint32_t dst_w,
                       uint32_t dst_h) {
    GMARK("copy_tex");
    PLAT_OWNER("plat_gpu_copy_tex");
    if (s_onehop) {
        oh_need_room(20, 0);
        oh_c3d_cmd(OHC_COPY);
    }
    u32* d = rec_put(CMD_COPY, 20);
    if (d != NULL) {
        d[0] = (u32)x | (u32)y << 16;
        d[1] = (u32)w | (u32)h << 16;
        d[2] = (u32)half;
        d[3] = handle;
        d[4] = dst_w | dst_h << 16;
    }
    if (s_onehop) {
        oh_after_c3d(OHC_COPY);
    }
}

void plat_gpu_frame_begin(void) {}

static uint32_t s_presents;
uint32_t plat_gpu_present_count(void) { return s_presents; }
static void resmode_poll(void);

static void frame_end_tail(void);

void plat_gpu_frame_end(uint16_t efb_w, uint16_t efb_h) {
    GMARK("frame_end");
    PLAT_OWNER("plat_gpu_frame_end");
    s_presents++;
    (void)efb_w;
    (void)efb_h;
    if (s_onehop) {
        s_ol_cut = 1; /* no cut at the frame's last draw */
        oh_need_room(0, 0);
        s_ol_total = s_ol_pre + s_rec[s_cur].now;
        s_ol_pre = 0;
        s_ol_cut = 0;
        oh_record_end(1);
    }
    rec_put(CMD_FRAME_END, 0);
    s_stats_frame.record_bytes = s_rec[s_cur].used;
    s_rec[s_cur].t_end = svcGetSystemTick();
    stall_point(1, s_frame_counter); /* stalltest=F,MS,g */
    submit(1);
    s_stats.draws = s_stats_frame.draws;
    s_stats.vertices = s_stats_frame.vertices;
    s_stats.state_changes = s_stats_frame.state_changes;
    s_stats.record_bytes = s_stats_frame.record_bytes;
    s_stats.segments = s_stats_frame.segments;
    s_stats.calls = s_stats_frame.calls;
    s_stats.vsh_draws = s_stats_frame.vsh_draws;
    s_stats.vsh_calls = s_stats_frame.vsh_calls;
    s_stats.vsh_indices = s_stats_frame.vsh_indices;
    s_stats.vsh_consts = s_stats_frame.vsh_consts;
    s_stats.stream_kb = s_stream_bytes >> 10;
    s_stats.stream_pending = s_stream_npending;
    memset(&s_stats_frame, 0, sizeof(s_stats_frame));
    bw_frame();
    s_frame_counter++;
    if (s_ar_frame > s_ar_framepk) {
        s_ar_framepk = s_ar_frame;
    }
    s_ar_frame = 0;
    if (s_fin_pending) {
        return; /* gxlatefence: the streams freed here may still be read by the record on the GPU; plat_gpu_frame_finish goes on */
    }
    frame_end_tail();
}

/* The part of the frame end that needs the previous record finished on the GPU. */
static void frame_end_tail(void) {
    stream_reap(0);
    if (s_onehop) {
        oh_log();
    }
    resmode_poll(); /* a resolution change asked for (Options, or switch resmodeflip) applies between two frames */
}

/* gxlatefence: the deferred second step (the GPU wait, the new record, the frame end's tail). */
static void fin_now(void) {
    s_fin_pending = 0;
    s_late_ovl_t += svcGetSystemTick() - s_fin_t0; /* the work done between the hand-over and here ran beside the GPU */
    s_late_n++;
    submit_finish();
    frame_end_tail();
}

void plat_gpu_frame_end_late(uint16_t efb_w, uint16_t efb_h) {
    s_fin_defer = s_latefence;
    plat_gpu_frame_end(efb_w, efb_h);
    s_fin_defer = 0;
}

void plat_gpu_frame_finish(void) { fin_if_pending(); }

void (*plat_gpu_sync_pre_hook)(void);

void plat_gpu_sync(void) {
    if (__atomic_load_n(&plat_gpu_closed, __ATOMIC_ACQUIRE)) {
        return;
    }
    if (plat_gpu_sync_pre_hook != NULL) {
        plat_gpu_sync_pre_hook();
    }
    GMARK("sync");
    s_stats.syncs++;
    fin_if_pending();
    end_segment();
    if (s_gpu_fence) {
        /* the callers read GPU results (GXPeekARGB) or free memory the GPU read (streams): wait until the GPU,
         * not only the render thread, is done. An empty segment's C3D_FrameBegin is that fence. */
        u32 seq = s_submit_seq;
        end_segment();
        gpu_fence_wait(seq);
    }
    wait_idle();
}

void plat_gpu_stats(PlatGpuStats* out) {
    *out = s_stats;
    out->submit_idle_us = (u32)(s_sub_idle_t / (SYSCLOCK_ARM11 / 1000000u));
    out->submit_fence_us = (u32)(s_sub_fence_t / (SYSCLOCK_ARM11 / 1000000u));
    out->gpu_sum_us = (u32)s_gpu_sum_t;
    out->late_ovl_us = (u32)(s_late_ovl_t / (SYSCLOCK_ARM11 / 1000000u));
    out->late_n = (u32)s_late_n;
    out->gpu_idle_us = s_nsi.idle;
    out->gpu_late_us = s_nsi.late;
    out->gpu_flush_us = s_nsi.flush;
    out->gpu_ents = s_nsi.ents;
    out->gpu_runs = s_nsi.runs;
    out->gpu_kpieces = s_kst.pieces;
    out->gpu_kstarts = s_kst.started;
    out->gpu_kdecl = s_kst.declined;
    out->gpu_krestarts = s_kst.restarts;
    out->gpu_kgap_us = s_kst.gap_us;
    out->gpu_kflush_us = s_kst.flush_us;
    out->gpu_kcuts = s_kst.replays;
}

/* ---- Textures (any thread; citro3d's TexInit only allocates) ---- */

/* ---- Big-texture pool (switch bigtexpool=KB, default 2048; 0 off) ----
 * A texture of 512 KB or more needs one contiguous block of linear memory, which a fragmented heap does not have
 * once a map runs (console build #790: a 608x480 picture, 1024x512 RGBA8 = 2 MB, failed every frame with 4.9 MB
 * free). One block taken at start-up holds one such texture when citro3d's own allocation fails. It is a
 * citro3d texture of its own (s_pool_tex), so a pooled texture copies its sampler defaults. */
static C3D_Tex s_pool_tex;
static int s_pool_on, s_pool_busy;
static u32 s_pool_uses, s_pool_fails;

static u32 c3d_fmt_bits(u32 f) {
    switch (f) {
    case GPU_RGBA8: return 32;
    case GPU_RGB8: return 24;
    case GPU_RGBA5551:
    case GPU_RGB565:
    case GPU_RGBA4:
    case GPU_LA8:
    case GPU_HILO8: return 16;
    case GPU_L8:
    case GPU_A8:
    case GPU_LA4:
    case GPU_ETC1A4: return 8;
    default: return 4;
    }
}

static void pool_init(void) {
    u32 kb = (u32)plat_switch_int("bigtexpool", 2048);
    if (kb == 0) {
        return;
    }
    u32 w = 1024, h = (kb << 10) / (1024u * 4u); /* RGBA8 rows of 1024 */
    h = h >= 512 ? 512 : h >= 256 ? 256 : 0;
    if (h != 0 && C3D_TexInit(&s_pool_tex, (u16)w, (u16)h, GPU_RGBA8)) {
        s_pool_on = 1;
        PLOG_I("gpu: big-texture pool %lu KB (bigtexpool)", (unsigned long)(s_pool_tex.size >> 10));
    } else {
        PLOG_W("gpu: no linear memory for the big-texture pool (%lu KB)", (unsigned long)kb);
    }
}

/* C3D_TexInit, else (a big texture) the pool. Caller holds the slot. */
static bool tex_init_lin(TexSlot* t, u32 width, u32 height, u32 fmt) {
    if (plat_linfail(1)) {
        return false;
    }
    if (C3D_TexInit(&t->tex, (u16)width, (u16)height, (GPU_TEXCOLOR)fmt)) {
        return true;
    }
    u32 bytes = width * height * c3d_fmt_bits(fmt) / 8u;
    if (!s_pool_on || bytes < (512u << 10)) {
        return false;
    }
    LightLock_Lock(&s_tex_lock);
    int ok = !s_pool_busy && bytes <= s_pool_tex.size;
    if (ok) {
        s_pool_busy = 1;
    }
    LightLock_Unlock(&s_tex_lock);
    if (!ok) {
        s_pool_fails++;
        return false;
    }
    t->tex = s_pool_tex;
    t->tex.fmt = (GPU_TEXCOLOR)fmt;
    t->tex.size = bytes;
    t->tex.width = (u16)width;
    t->tex.height = (u16)height;
    t->pooled = 1;
    s_pool_uses++;
    PLOG_I("gpu: a %lux%lu texture (format %lu, %lu KB) in the big-texture pool (use %lu)", (unsigned long)width,
           (unsigned long)height, (unsigned long)fmt, (unsigned long)(bytes >> 10), (unsigned long)s_pool_uses);
    return true;
}

/* Live copy targets by where their memory is (index 1: VRAM): count and bytes, for the vramstats lines. */
static u32 s_ct_n[2], s_ct_bytes[2];

void plat_gpu_ct_live(uint32_t* vram_n, uint32_t* vram_bytes, uint32_t* lin_n, uint32_t* lin_bytes) {
    *vram_n = __atomic_load_n(&s_ct_n[1], __ATOMIC_RELAXED);
    *vram_bytes = __atomic_load_n(&s_ct_bytes[1], __ATOMIC_RELAXED);
    *lin_n = __atomic_load_n(&s_ct_n[0], __ATOMIC_RELAXED);
    *lin_bytes = __atomic_load_n(&s_ct_bytes[0], __ATOMIC_RELAXED);
}

static void ct_account(const TexSlot* t, int dir) {
    int v = t->ct_vram != 0;
    if (dir > 0) {
        __atomic_add_fetch(&s_ct_n[v], 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&s_ct_bytes[v], t->tex.size, __ATOMIC_RELAXED);
    } else {
        __atomic_sub_fetch(&s_ct_n[v], 1, __ATOMIC_RELAXED);
        __atomic_sub_fetch(&s_ct_bytes[v], t->tex.size, __ATOMIC_RELAXED);
    }
}

/* The texture's memory back: a copy target's table slot, else C3D_TexDelete. */
static void tex_data_delete(TexSlot* t) {
    if (t->is_target) {
        ct_account(t, -1);
    }
    if (t->ct_table) {
        plat_vtable_ct_free(t->tex.data);
    } else {
        C3D_TexDelete(&t->tex);
    }
}

/* C3D_TexDelete, or the pool back. s_tex_lock held. */
static void tex_delete_locked(TexSlot* t) {
    if (t->pooled) {
        s_pool_busy = 0;
    } else {
        tex_data_delete(t);
    }
}

static u32 tex_alloc_slot(void) {
    LightLock_Lock(&s_tex_lock);
    /* Release every texture whose last use has left the GPU first, so its
     * memory (VRAM for copy targets) is back before the new one is made. */
    for (u32 i = 1; i < MAX_TEX; i++) {
        TexSlot* t = &s_tex[i];
        /* a slot with a render target is released by the render thread
         * (reap_targets): citro3d deletes targets only outside a frame */
        if (t->pending_free && t->target == NULL && s_frame_counter >= t->free_after_frame &&
            __atomic_load_n(&t->dt_busy, __ATOMIC_ACQUIRE) == 0) {
            tex_delete_locked(t);
            memset(t, 0, sizeof(*t));
        }
    }
    for (u32 i = 1; i < MAX_TEX; i++) {
        TexSlot* t = &s_tex[i];
        if (!t->live && !t->pending_free) {
            t->live = 1;
            if (s_tex_seen[i >> 5] & 1u << (i & 31)) {
                plat_tex_epoch_bump(); /* gxone: blocks that named this handle hold the old texture's words */
            }
            s_tex_seen[i >> 5] |= 1u << (i & 31);
            LightLock_Unlock(&s_tex_lock);
            return i;
        }
    }
    LightLock_Unlock(&s_tex_lock);
    return 0;
}

/* Render thread, between frames: frees the copy targets whose textures were
 * released (C3D_RenderTargetDelete panics inside a frame). */
static int s_copy_full = 1; /* switch copyfull: a copy fills its whole power-of-two texture (e31fb632) */
static int s_gx_entries; /* GX queue entries the strip copies of this record use (the queue holds 32) */
static int s_scratch_pending; /* a strip's TextureCopy that reads the scratch target is queued and not yet drained */

int plat_gpu_copy_fills_target(void) { return s_copy_full; }

static void reap_targets(void) {
    s_gx_entries = 0;
    s_scratch_pending = 0; /* the record's C3D_FrameBegin waited for the queue */
    RPHASE(4);
    LightLock_Lock(&s_tex_lock);
    for (u32 i = 1; i < MAX_TEX; i++) {
        TexSlot* t = &s_tex[i];
        if (t->pending_free && t->target != NULL && s_frame_counter >= t->free_after_frame) {
            PLOG_I("gpu: reap copy target %lu at frame %lu", (unsigned long)i, (unsigned long)s_frame_counter);
            RPHASE(5);
            C3D_RenderTargetDelete(t->target);
            RPHASE(4);
            tex_data_delete(t);
            memset(t, 0, sizeof(*t));
        }
    }
    LightLock_Unlock(&s_tex_lock);
}

uint32_t plat_gpu_tex_create(uint32_t width, uint32_t height, uint32_t fmt, const void* pixels, uint32_t bytes) {
    GMARK("tex_create");
    if (width < 8 || height < 8 || width > 1024 || height > 1024) {
        return 0;
    }
    u32 h = tex_alloc_slot();
    if (h == 0) {
        return 0;
    }
    TexSlot* t = &s_tex[h];
    if (!tex_init_lin(t, width, height, fmt)) {
        t->live = 0;
        return 0;
    }
    memcpy(t->tex.data, pixels, bytes < t->tex.size ? bytes : t->tex.size);
    tex_clean(&t->tex);
    return h;
}

int plat_gpu_tex_info(uint32_t handle, uint32_t* fmt, uint32_t* place, uint32_t* bytes) {
    if (handle == 0 || handle >= MAX_TEX || !s_tex[handle].live || s_tex[handle].tex.data == NULL) {
        return 0;
    }
    const TexSlot* t = &s_tex[handle];
    uintptr_t a = (uintptr_t)t->tex.data;
    *fmt = (uint32_t)t->tex.fmt;
    *place = a >= 0x1F000000u && a < 0x1F600000u ? 1u : a >= 0x1E800000u && a < 0x1EA00000u ? 2u : 0u;
    *bytes = (uint32_t)t->tex.size;
    return 1;
}

/* plat_gpu_tex_create in two steps, for a caller that writes level 0 itself: the texture's memory (*size bytes;
 * its contents undefined, as after plat_gpu_tex_create past `bytes`), then plat_gpu_tex_create_end once written. */
uint32_t plat_gpu_tex_create_begin(uint32_t width, uint32_t height, uint32_t fmt, void** data, uint32_t* size) {
    GMARK("tex_create");
    if (width < 8 || height < 8 || width > 1024 || height > 1024) {
        return 0;
    }
    u32 h = tex_alloc_slot();
    if (h == 0) {
        return 0;
    }
    TexSlot* t = &s_tex[h];
    if (!tex_init_lin(t, width, height, fmt)) {
        t->live = 0;
        return 0;
    }
    *data = t->tex.data;
    *size = t->tex.size;
    return h;
}

void plat_gpu_tex_create_end(uint32_t handle) { tex_clean(&s_tex[handle].tex); }

uint32_t plat_gpu_tex_max_levels(uint32_t width, uint32_t height) {
    if (width < 8 || height < 8 || width > 1024 || height > 1024) {
        return 0;
    }
    return (uint32_t)C3D_TexCalcMaxLevel(width, height);
}

uint32_t plat_gpu_tex_create_mip(uint32_t width, uint32_t height, uint32_t fmt, const void* pixels, uint32_t bytes,
                                 const void* mip_pixels, uint32_t mip_bytes, uint32_t levels) {
    if (levels == 0 || levels > plat_gpu_tex_max_levels(width, height)) {
        return plat_gpu_tex_create(width, height, fmt, pixels, bytes);
    }
    u32 h = tex_alloc_slot();
    if (h == 0) {
        return 0;
    }
    TexSlot* t = &s_tex[h];
    if (plat_linfail(1) || !C3D_TexInitWithParams(&t->tex, NULL,
                               (C3D_TexInitParams){(u16)width, (u16)height, (u8)levels, (GPU_TEXCOLOR)fmt, GPU_TEX_2D, false})) {
        t->live = 0;
        return 0;
    }
    /* level 0 first, then the levels in order: citro3d's layout (C3D_TexGetImagePtr) */
    u32 total = C3D_TexCalcTotalSize(t->tex.size, levels);
    memcpy(t->tex.data, pixels, bytes < t->tex.size ? bytes : t->tex.size);
    if (mip_bytes > total - t->tex.size) {
        mip_bytes = total - t->tex.size;
    }
    memcpy((u8*)t->tex.data + t->tex.size, mip_pixels, mip_bytes);
    plat_gpu_clean(t->tex.data, total);
    return h;
}

/* ---- texdt (switch, default 0): texture tiling by the GPU transfer engine (plan step 3b) ----
 * The caller decodes a texture into a linear staging block (a small linear-memory arena, 16 KB granules) in the
 * texture's own format (RGBA8, RGB565, RGBA5551, RGBA4; top row first, no padding). plat_gpu_tex_create_xfer makes
 * the texture and queues a job; the render thread issues it right after C3D_FrameBegin of its next record as a
 * GX_DisplayTransfer (linear to 8x8 Morton tiles, FLIP_VERT so that row 0 lands in the last tile row, as the CPU
 * tiler's t = 0 convention). The GX queue runs entries in order, so the transfer is done before that record's
 * command list, and every record that samples the texture is submitted after its creation. Nothing on the game
 * thread waits for the GPU: a job that finds no free staging block is not made (the caller tiles on the CPU).
 * The staging block and the texture's memory are busy until the record that carried the transfer is done on the
 * GPU (s_gpu_done_seq, the gpufence); a texture freed meanwhile is released only afterwards (TexSlot.dt_busy).
 * texdt=2 verifies: the texture is tiled by the caller on the CPU as before, the same input is also transferred
 * into a second block, and when the transfer is done both are compared byte for byte (mismatches are logged and
 * counted; the picture is the CPU's). A job the record cannot issue (the 32-entry GX queue is nearly full, budget
 * s_gx_entries) is tiled on the render thread by the CPU from the same staging block.
 * Switches: texdt (0/1/2), texdtflip (default 1: FLIP_VERT), texdtarena (staging arena KB, default 512, 256..1024),
 * texdtmin (smallest texture in texels that uses it, default 2048; texdt=2 tests from 64). Needs gpufence=1. */
#define DT_GRAN (16u * 1024u)
#define DT_JOBS 64
typedef struct {
    u8 state; /* 0 free, 1 queued, 2 issued */
    u8 verify;
    u8 fmt;
    u32 handle, w, h, bytes, seq;
    u8 *stage, *vbuf;
} DtJob;
static int s_dt_on, s_dt_inited, s_dt_flip = 1;
static u32 s_dt_min = 2048;
static u8* s_dt_arena;
static u32 s_dt_ngran;
static u64 s_dt_map;      /* bit per granule: in use */
static u8 s_dt_len[64];   /* granules of the block that starts at each index */
static LightLock s_dt_lock;
static DtJob s_dtj[DT_JOBS];
static struct {
    unsigned made, issued, cpu_render, cpu_nojob, vqueued, vok, vbad, vskip, nostage, hw_peak;
    u32 records;
} s_dts;

static int dt_gx_fmt(u32 fmt) {
    switch (fmt) {
    case PLAT_TEXFMT_RGBA8: return GX_TRANSFER_FMT_RGBA8;
    case PLAT_TEXFMT_RGB565: return GX_TRANSFER_FMT_RGB565;
    case PLAT_TEXFMT_RGBA5551: return GX_TRANSFER_FMT_RGB5A1;
    case PLAT_TEXFMT_RGBA4: return GX_TRANSFER_FMT_RGBA4;
    default: return -1;
    }
}

int plat_gpu_xfer_mode(void) {
    if (!s_dt_inited) {
        s_dt_inited = 1;
        int m = plat_switch_int("texdt", 0);
        if (m < 0 || m > 2) {
            m = 0;
        }
        if (m != 0 && plat_switch_int("gpufence", 1) == 0) {
            PLOG_W("texdt: off (needs gpufence=1)");
            m = 0;
        }
        if (m != 0) {
            u32 kb = (u32)plat_switch_int("texdtarena", 512);
            kb = kb < 256 ? 256 : kb > 1024 ? 1024 : kb & ~15u;
            s_dt_arena = linearMemAlign(kb * 1024u, 128);
            if (s_dt_arena == NULL) {
                PLOG_W("texdt: off (no %u KB of linear memory for the staging arena)", (unsigned)kb);
                m = 0;
            } else {
                s_dt_ngran = kb * 1024u / DT_GRAN;
                s_dt_flip = plat_switch_int("texdtflip", 1) != 0;
                s_dt_min = (u32)plat_switch_int("texdtmin", 2048);
                if (m == 2 && s_dt_min > 64) {
                    s_dt_min = 64;
                }
                LightLock_Init(&s_dt_lock);
                PLOG_I("texdt: mode %d, staging arena %u KB, flip %d, from %u texels", m, (unsigned)kb, s_dt_flip,
                       (unsigned)s_dt_min);
            }
        }
        s_dt_on = m;
    }
    return s_dt_on;
}

uint32_t plat_gpu_xfer_min_texels(void) { return s_dt_min; }

/* A linear staging block of `bytes` (at most half the arena), 16 KB aligned, or NULL. `reserve_half`: only if at
 * least half the arena stays free (the core-2 decoder, which holds blocks until the bind). Any thread. */
void* plat_gpu_stage_alloc(uint32_t bytes, int reserve_half) {
    if (!s_dt_on || bytes == 0 || bytes > s_dt_ngran * DT_GRAN / 2) {
        return NULL;
    }
    u32 n = (bytes + DT_GRAN - 1) / DT_GRAN, ng = s_dt_ngran;
    u64 want = (n >= 64 ? ~0ull : ((1ull << n) - 1));
    void* res = NULL;
    LightLock_Lock(&s_dt_lock);
    u32 used = (u32)__builtin_popcountll(s_dt_map);
    if (!reserve_half || used + n <= ng / 2) {
        for (u32 i = 0; i + n <= ng; i++) {
            if ((s_dt_map & (want << i)) == 0) {
                s_dt_map |= want << i;
                s_dt_len[i] = (u8)n;
                res = s_dt_arena + (size_t)i * DT_GRAN;
                if (used + n > s_dts.hw_peak) {
                    s_dts.hw_peak = used + n;
                }
                break;
            }
        }
    }
    if (res == NULL) {
        s_dts.nostage++;
    }
    LightLock_Unlock(&s_dt_lock);
    return res;
}

static void dt_stage_free_locked(void* p) {
    u32 i = (u32)((u8*)p - s_dt_arena) / DT_GRAN, n = s_dt_len[i];
    s_dt_map &= ~((n >= 64 ? ~0ull : ((1ull << n) - 1)) << i);
    s_dt_len[i] = 0;
}

void plat_gpu_stage_free(void* p) {
    if (p == NULL) {
        return;
    }
    LightLock_Lock(&s_dt_lock);
    dt_stage_free_locked(p);
    LightLock_Unlock(&s_dt_lock);
}

/* The writer's cache lines go to memory (call on the thread that wrote the block: the cores' L1 caches are not
 * cleaned by another core's maintenance). */
void plat_gpu_stage_flush(void* p, uint32_t bytes) { plat_gpu_clean(p, bytes); }

static u32 dt_morton(u32 x, u32 y) {
    return (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);
}

/* what the transfer engine makes, by the CPU: linear rows (row 0 first) into 8x8 Morton tiles */
static void dt_cpu_tile(const u8* lin, u32 w, u32 h, u32 bpp, u8* out) {
    u32 tw = w >> 3;
    for (u32 y = 0; y < h; y++) {
        u32 my = s_dt_flip ? h - 1 - y : y;
        const u8* row = lin + (size_t)y * w * bpp;
        for (u32 x = 0; x < w; x++) {
            u32 idx = ((my >> 3) * tw + (x >> 3)) * 64 + dt_morton(x & 7, my & 7);
            if (bpp == 4) {
                ((u32*)out)[idx] = ((const u32*)row)[x];
            } else {
                ((u16*)out)[idx] = ((const u16*)row)[x];
            }
        }
    }
}

static void dt_job_done(DtJob* j) {
    TexSlot* t = &s_tex[j->handle];
    dt_stage_free_locked(j->stage);
    if (j->vbuf != NULL) {
        dt_stage_free_locked(j->vbuf);
    }
    __atomic_sub_fetch(&t->dt_busy, 1, __ATOMIC_RELEASE);
    memset(j, 0, sizeof(*j));
}

/* Locked: a free job slot, or NULL. */
static DtJob* dt_job_new(void) {
    for (u32 i = 0; i < DT_JOBS; i++) {
        if (s_dtj[i].state == 0) {
            return &s_dtj[i];
        }
    }
    return NULL;
}

static void dt_job_fill(DtJob* j, u32 handle, u32 w, u32 h, u32 fmt, u32 bytes, u8* stage, u8* vbuf) {
    j->state = 1;
    j->verify = vbuf != NULL;
    j->fmt = (u8)fmt;
    j->handle = handle;
    j->w = w;
    j->h = h;
    j->bytes = bytes;
    j->stage = stage;
    j->vbuf = vbuf;
    __atomic_add_fetch(&s_tex[handle].dt_busy, 1, __ATOMIC_RELEASE);
}

/* The texture `stage` is the linear form of. Takes the block over (freed on failure too). 0: not made, the caller
 * tiles on the CPU. */
uint32_t plat_gpu_tex_create_xfer(uint32_t width, uint32_t height, uint32_t fmt, void* stage, uint32_t bytes) {
    GMARK("tex_create_xfer");
    if (!s_dt_on || dt_gx_fmt(fmt) < 0 || width < 8 || height < 8 || width > 1024 || height > 1024) {
        plat_gpu_stage_free(stage);
        return 0;
    }
    u32 h = tex_alloc_slot();
    if (h == 0) {
        plat_gpu_stage_free(stage);
        return 0;
    }
    TexSlot* t = &s_tex[h];
    if (!tex_init_lin(t, width, height, fmt) || t->tex.size != bytes) {
        if (t->pooled) {
            LightLock_Lock(&s_tex_lock);
            tex_delete_locked(t);
            LightLock_Unlock(&s_tex_lock);
        } else if (t->tex.data != NULL) {
            C3D_TexDelete(&t->tex);
        }
        memset(t, 0, sizeof(*t));
        plat_gpu_stage_free(stage);
        return 0;
    }
    GSPGPU_InvalidateDataCache(t->tex.data, t->tex.size); /* no stale line of the memory's earlier use is written back over the transfer */
    LightLock_Lock(&s_dt_lock);
    DtJob* j = dt_job_new();
    if (j != NULL) {
        dt_job_fill(j, h, width, height, fmt, bytes, stage, NULL);
        s_dts.made++;
    }
    LightLock_Unlock(&s_dt_lock);
    if (j == NULL) {
        /* no job slot: tile here from the block (CPU, no wait) */
        dt_cpu_tile(stage, width, height, bytes / (width * height), t->tex.data);
        tex_clean(&t->tex);
        plat_gpu_stage_free(stage);
        s_dts.cpu_nojob++;
    }
    return h;
}

/* texdt=2: `handle` was tiled by the CPU (create_begin/end); `stage` is the same texels linear. The transfer into a
 * second block is compared with the texture's memory when it is done. Takes the block over. */
void plat_gpu_tex_xfer_verify(uint32_t handle, void* stage, uint32_t bytes) {
    TexSlot* t = &s_tex[handle];
    u8* vbuf = plat_gpu_stage_alloc(bytes, 0);
    LightLock_Lock(&s_dt_lock);
    DtJob* j = vbuf != NULL ? dt_job_new() : NULL;
    if (j != NULL) {
        GSPGPU_InvalidateDataCache(vbuf, bytes);
        dt_job_fill(j, handle, t->tex.width, t->tex.height, (u32)t->tex.fmt, bytes, stage, vbuf);
        s_dts.vqueued++;
    } else {
        s_dts.vskip++;
        dt_stage_free_locked(stage);
        if (vbuf != NULL) {
            dt_stage_free_locked(vbuf);
        }
    }
    LightLock_Unlock(&s_dt_lock);
}

/* Render thread, after C3D_FrameBegin of record `seq`: the queued jobs become transfers in this frame's GX queue. */
static void dt_issue(u32 seq) {
    if (!s_dt_on) {
        return;
    }
    s_dts.records++;
    LightLock_Lock(&s_dt_lock);
    for (u32 i = 0; i < DT_JOBS; i++) {
        DtJob* j = &s_dtj[i];
        if (j->state != 1) {
            continue;
        }
        TexSlot* t = &s_tex[j->handle];
        if (s_gx_entries + 1 > 24) {
            if (!j->verify) {
                dt_cpu_tile(j->stage, j->w, j->h, j->bytes / (j->w * j->h), t->tex.data);
                plat_gpu_clean(t->tex.data, j->bytes);
                s_dts.cpu_render++;
            } else {
                s_dts.vskip++;
            }
            dt_job_done(j);
            continue;
        }
        u32* dst = (u32*)(j->verify ? j->vbuf : (u8*)t->tex.data);
        int gf = dt_gx_fmt(j->fmt);
        GX_DisplayTransfer((u32*)j->stage, GX_BUFFER_DIM(j->w, j->h), dst, GX_BUFFER_DIM(j->w, j->h),
                           GX_TRANSFER_FLIP_VERT(s_dt_flip) | GX_TRANSFER_OUT_TILED(1) | GX_TRANSFER_RAW_COPY(0) |
                               GX_TRANSFER_IN_FORMAT(gf) | GX_TRANSFER_OUT_FORMAT(gf) |
                               GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO));
        s_gx_entries++;
        j->seq = seq;
        j->state = 2;
        s_dts.issued++;
    }
    LightLock_Unlock(&s_dt_lock);
}

/* The jobs whose record is done on the GPU: verify compares, the blocks and the texture are released. */
static void dt_reap(void) {
    if (!s_dt_on) {
        return;
    }
    u32 done = __atomic_load_n(&s_gpu_done_seq, __ATOMIC_ACQUIRE);
    LightLock_Lock(&s_dt_lock);
    for (u32 i = 0; i < DT_JOBS; i++) {
        DtJob* j = &s_dtj[i];
        if (j->state != 2 || (s32)(done - j->seq) < 0) {
            continue;
        }
        if (j->verify) {
            TexSlot* t = &s_tex[j->handle];
            GSPGPU_InvalidateDataCache(j->vbuf, j->bytes);
            if (memcmp(j->vbuf, t->tex.data, j->bytes) == 0) {
                s_dts.vok++;
            } else {
                u32 bad = 0, first = 0;
                for (u32 k = 0; k < j->bytes; k++) {
                    if (j->vbuf[k] != ((u8*)t->tex.data)[k] && bad++ == 0) {
                        first = k;
                    }
                }
                if (s_dts.vbad++ < 24) {
                    PLOG_W("texdt: verify MISMATCH %ux%u fmt %u flip %d: %u of %u bytes differ, first at %u (engine %02X, cpu %02X)",
                           (unsigned)j->w, (unsigned)j->h, (unsigned)j->fmt, s_dt_flip, (unsigned)bad, (unsigned)j->bytes,
                           (unsigned)first, (unsigned)j->vbuf[first], (unsigned)((u8*)t->tex.data)[first]);
                }
            }
        }
        dt_job_done(j);
    }
    LightLock_Unlock(&s_dt_lock);
    if (s_dts.records != 0 && s_dts.records % 600 == 0) {
        PLOG_I("texdt: made %u, issued %u, cpu on render thread %u (GX queue full), cpu no job slot %u, no staging block %u, "
               "arena peak %u of %u granules; verify queued %u ok %u BAD %u skipped %u",
               s_dts.made, s_dts.issued, s_dts.cpu_render, s_dts.cpu_nojob, s_dts.nostage, s_dts.hw_peak, (unsigned)s_dt_ngran,
               s_dts.vqueued, s_dts.vok, s_dts.vbad, s_dts.vskip);
    }
}

/* VRAM budget helpers (copy targets): the largest block vramAlloc can still give. */
static u32 vram_largest_kb(void) {
    if (s_vtable) {
        return 0; /* the VRAM table owns all VRAM; probing with vramAlloc would break its rule */
    }
    for (u32 kb = 3072; kb >= 64; kb -= 64) {
        void* p = vramAlloc(kb * 1024);
        if (p != NULL) {
            vramFree(p);
            return kb;
        }
    }
    return 0;
}

uint32_t plat_gpu_vram_largest_kb(void) { return vram_largest_kb(); }

static void* s_scratch_mem; /* VRAM for the strip copies (scratch_get); NULL: none */
#define SCRATCH_BYTES (256 * 1024)
static int s_scratch_in_screen; /* efbpack: s_scratch_mem is the screen target's colour buffer (copy_to_texture) */
static C3D_RenderTarget* s_screen;

static C3D_Tex s_efb_tex;

/* The EFB's memory is fixed for the whole run (docs/PORT_3DS_QTM.md, "VRAM table"): a colour zone in bank A and a depth
 * zone at the start of bank B, both as large as the footprint mode needs (GC Native, or GC Wide when it booted in it).
 * A resolution mode lays its EFB rows into the start of the zones (efb_bind); the rest of a zone is a texture arena
 * of the table (memplace.c), taken back when a larger mode comes (resmode_apply). The screen target sits behind the
 * colour zone, outside every mode's colour view, and does not move. */
static struct {
    u8 *c, *d, *scr;
    u32 czone, dzone, scr_bytes;
    int mode; /* the footprint mode: 0 (GC Native) or 1 (GC Wide) */
    int ok;
} s_fp;

/* The memory a mode's EFB needs, and whether it fits the zones: the views must stay inside VRAM and clear of the other
 * buffer and the screen (Azahar keeps a view as one surface). 1 when it does. */
static int efb_layout(int mode, u32* csize, u32* dsize, u32* m0_out) {
    ResGeom g;
    res_geom(mode, &g);
    const u32 m0 = (u32)(g.target_h - g.win_y1), m1 = (u32)(g.target_h - g.win_y0);
    const u32 crow = (u32)g.target_w * 4, drow = (u32)g.target_w * 3;
    const u32 cs = (m1 - m0) * crow, ds = (m1 - m0) * drow;
    const uintptr_t vlo = OS_VRAM_VADDR, vhi = OS_VRAM_VADDR + OS_VRAM_SIZE;
    const uintptr_t cb = (uintptr_t)s_fp.c - m0 * crow, ce = cb + (uintptr_t)g.target_h * crow;
    const uintptr_t db = (uintptr_t)s_fp.d - m0 * drow, de = db + (uintptr_t)g.target_h * drow;
    const uintptr_t sc = (uintptr_t)s_fp.scr, se = sc + s_fp.scr_bytes;
    *csize = cs;
    *dsize = ds;
    *m0_out = m0;
    return s_fp.ok && cs <= s_fp.czone && ds <= s_fp.dzone && cb >= vlo && ce <= vhi && db >= vlo && de <= vhi &&
           ((uintptr_t)s_fp.d >= ce || (uintptr_t)s_fp.d + ds <= cb) && ((uintptr_t)s_fp.c >= de || (uintptr_t)s_fp.c + cs <= db) &&
           (sc >= ce || se <= cb) && (sc >= de || se <= db);
}

/* Lay the EFB of the mode in force (the globals of res_set) into the zones and bind the render target to it: made the
 * first time, then its framebuffer is set again in place (the target object stays: stereo and the render thread hold it).
 * The allocated rows are cleared (C3D_RenderTargetClear would fill the whole view). The GPU is idle. */
static void efb_bind(void) {
    u32 csize, dsize, m0;
    efb_layout(s_resmode, &csize, &dsize, &m0);
    const u32 crow = (u32)TARGET_W * 4, drow = (u32)TARGET_W * 3;
    u8* c = s_fp.c;
    u8* d = s_fp.d;
    u8* cb = c - m0 * crow;
    u8* db = d - m0 * drow;
    static C3D_Tex ct, st;
    memset(&ct, 0, sizeof(ct));
    ct.data = cb;
    ct.fmt = GPU_RGBA8;
    ct.width = (u16)TARGET_W;
    ct.height = (u16)TARGET_H;
    ct.size = (u32)TARGET_H * crow;
    if (s_efb == NULL) {
        s_efb = C3D_RenderTargetCreateFromTex(&ct, GPU_TEXFACE_2D, 0, -1);
    } else {
        C3D_FrameBufTex(&s_efb->frameBuf, &ct, GPU_TEXFACE_2D, 0);
    }
    if (s_screen == NULL) {
        memset(&st, 0, sizeof(st));
        st.data = s_fp.scr;
        st.fmt = GPU_RGB8;
        st.width = 240;
        st.height = 400;
        st.size = s_fp.scr_bytes;
        s_screen = C3D_RenderTargetCreateFromTex(&st, GPU_TEXFACE_2D, 0, -1);
    }
    if (s_efb == NULL || s_screen == NULL) {
        plat_fatal("gpu: efbpack: no render target objects");
    }
    C3D_FrameBufDepth(&s_efb->frameBuf, (void*)db, GPU_RB_DEPTH24);
    C3D_SyncMemoryFill((u32*)c, 0x000000FF, (u32*)(c + csize), GX_FILL_TRIGGER | GX_FILL_32BIT_DEPTH, (u32*)d, 0,
                       (u32*)(d + dsize), GX_FILL_TRIGGER | GX_FILL_24BIT_DEPTH);
    s_win_m0 = m0;
    s_win_rows = (u32)(TARGET_H - EFB_WIN_Y0) - m0;
    s_clip_y0 = EFB_WIN_Y0;
    s_clip_y1 = EFB_WIN_Y1;
    s_depth24 = 1;
    s_vfixed.efb_color = c;
    s_vfixed.efb_color_bytes = csize;
    s_vfixed.efb_color_zone = s_fp.czone;
    s_vfixed.efb_depth = d;
    s_vfixed.efb_depth_bytes = dsize;
    s_vfixed.efb_depth_zone = s_fp.dzone;
    s_vfixed.screen = s_fp.scr;
    s_vfixed.screen_bytes = s_fp.scr_bytes;
    s_vfixed.scratch_bytes = SCRATCH_BYTES;
}

/* The EFB colour buffer viewed as a texture, for EFB copies (the view's rows are the sampled texture's). */
static void efb_tex_set(void) {
    memset(&s_efb_tex, 0, sizeof(s_efb_tex));
    s_efb_tex.data = s_efb->frameBuf.colorBuf;
    s_efb_tex.fmt = GPU_RGBA8;
    s_efb_tex.width = TARGET_W;
    s_efb_tex.height = VIEW_H;
    s_efb_tex.size = TARGET_W * VIEW_H * 4;
    s_efb_tex.param = GPU_TEXTURE_MAG_FILTER(GPU_LINEAR) | GPU_TEXTURE_MIN_FILTER(GPU_LINEAR) |
                      GPU_TEXTURE_WRAP_S(GPU_CLAMP_TO_EDGE) | GPU_TEXTURE_WRAP_T(GPU_CLAMP_TO_EDGE);
}

/* efbpack: the two zones, the screen target and the EFB of the mode in force (gpu init, before anything else is in VRAM).
 * VRAM is two 3 MiB banks (A 0x1F000000, B 0x1F300000); citro3d's rule is kept: colour and depth in different banks.
 *   bank A: [colour view rows 0..311: free][colour zone: 1248 KB of rows + the view's rows behind them: 1424 KB]
 *           [screen 281 KB][free ...]
 *   bank B: [depth zone 936 KB (D24)][free ...]   (GC Native; the numbers of the footprint mode)
 *   The depth view's rows 0..311 are the end of bank A (free memory).
 * "View rows" are declared to the GPU and never accessed; the free blocks in them are given to anything later (copy
 * targets, the VRAM tier). The screen target is placed outside the colour view. vramAllocAt is first fit, so a guard
 * block places the colour; every address is checked and any surprise falls back to efbpack=0. 1 when made. */
static int efb_pack_create(void) {
    ResGeom f;
    res_geom(s_fp.mode, &f);
    const u32 fm0 = (u32)(f.target_h - f.win_y1), fm1 = (u32)(f.target_h - f.win_y0);
    const u32 fcrow = (u32)f.target_w * 4, fdrow = (u32)f.target_w * 3;
    const u32 scr_bytes = 240 * 400 * 3;
    s_fp.czone = (u32)f.win_y1 * fcrow; /* the window's rows and the view rows behind them (the screen starts after the view) */
    s_fp.dzone = (fm1 - fm0) * fdrow;
    s_fp.scr_bytes = scr_bytes;
    void* g1 = vramAllocAt(fm0 * fcrow, VRAM_ALLOC_A);
    u8* c = vramAllocAt(s_fp.czone, VRAM_ALLOC_A);
    u8* scr = vramAllocAt(scr_bytes, VRAM_ALLOC_A);
    u8* d = vramAllocAt(s_fp.dzone, VRAM_ALLOC_B);
    if (g1 != NULL) {
        vramFree(g1);
    }
    s_fp.c = c;
    s_fp.d = d;
    s_fp.scr = scr;
    s_fp.ok = c != NULL && d != NULL && scr != NULL && (uintptr_t)c >= OS_VRAM_VADDR + fm0 * fcrow && (uintptr_t)scr >= (uintptr_t)c + s_fp.czone;
    u32 cs, ds, m0;
    if (!s_fp.ok || !efb_layout(s_resmode, &cs, &ds, &m0)) {
        PLOG_W("efbpack: VRAM layout not as planned (colour %p depth %p screen %p): efbpack=0", (void*)c, (void*)d, (void*)scr);
        if (c != NULL) vramFree(c);
        if (d != NULL) vramFree(d);
        if (scr != NULL) vramFree(scr);
        s_fp.ok = 0;
        return 0;
    }
    efb_bind();
    PLOG_I("efbpack=2: EFB colour %lu KB at %p (view %p), depth D24 %lu KB at %p (view %p), screen at %p; zones %lu + %lu KB, "
           "footprint mode %d",
           (unsigned long)(s_vfixed.efb_color_bytes >> 10), (void*)c, (void*)s_efb->frameBuf.colorBuf,
           (unsigned long)(s_vfixed.efb_depth_bytes >> 10), (void*)d, (void*)s_efb->frameBuf.depthBuf, (void*)scr,
           (unsigned long)(s_fp.czone >> 10), (unsigned long)(s_fp.dzone >> 10), s_fp.mode);
    return 1;
}

uint32_t plat_gpu_tex_create_target(uint32_t width, uint32_t height, uint32_t fmt) {
    GMARK("tex_create_target");
    if (plat_linfail(2)) {
        return 0;
    }
    u32 h = tex_alloc_slot();
    if (h == 0) {
        return 0;
    }
    TexSlot* t = &s_tex[h];
    /* VRAM when it has room (the EFB and its depth buffer take 4 of its
     * 6 MB, 2.1 to 2.4 with efbpack). citro3d renders only to VRAM textures, so when it has no room
     * the texture is in linear memory and copy_to_texture fills it through
     * the VRAM scratch target in strips. vramfail=1 forces that path. */
    static int s_vramfail = -1;
    if (s_vramfail < 0) {
        s_vramfail = plat_switch_int("vramfail", 0);
    }
    if (s_vramfail != 1 && s_vtable) {
        /* vramtable: a fixed slot of the table (memplace.c), a texture object over it as citro3d's VRAM init makes */
        u32 bytes = width * height * c3d_fmt_bits(fmt) / 8u;
        void* mem = plat_vtable_ct_alloc(bytes);
        if (mem != NULL) {
            memset(&t->tex, 0, sizeof(t->tex));
            t->tex.data = mem;
            t->tex.fmt = (GPU_TEXCOLOR)fmt;
            t->tex.width = (u16)width;
            t->tex.height = (u16)height;
            t->tex.size = bytes;
            t->ct_table = 1;
            t->ct_vram = 1;
            t->is_target = 1;
            ct_account(t, 1);
            return h;
        }
        plat_vt_note_target(&t->tex); /* the linear init below is a copy target, not a texture for the tier */
    } else if (s_vramfail != 1 && C3D_TexInitVRAM(&t->tex, (u16)width, (u16)height, (GPU_TEXCOLOR)fmt)) {
        t->is_target = 1;
        t->ct_vram = 1;
        ct_account(t, 1);
        return h;
    }
    PLOG_W("gpu: no VRAM for a %lux%lu copy target, format %lu (%lu KB): free %lu KB, largest block %lu KB%s",
           (unsigned long)width, (unsigned long)height, (unsigned long)fmt,
           (unsigned long)(width * height * (fmt == GPU_RGBA8 ? 4 : 2) / 1024),
           (unsigned long)(vramSpaceFree() / 1024), (unsigned long)vram_largest_kb(),
           s_scratch_mem ? "; filled through the scratch target" : "; no scratch target");
    if (!C3D_TexInit(&t->tex, (u16)width, (u16)height, (GPU_TEXCOLOR)fmt)) {
        t->live = 0;
        return 0;
    }
    /* the GPU writes this memory by transfer only: start it defined (clear) and out of the CPU cache */
    memset(t->tex.data, 0, t->tex.size);
    plat_gpu_clean(t->tex.data, t->tex.size);
    t->is_target = 1;
    t->via_scratch = s_scratch_mem != NULL;
    ct_account(t, 1);
    return h;
}

void plat_gpu_tex_free(uint32_t handle) {
    GMARK("tex_free");
    if (handle == 0 || handle >= MAX_TEX) {
        return;
    }
    LightLock_Lock(&s_tex_lock);
    TexSlot* t = &s_tex[handle];
    t->live = 0;
    t->pending_free = 1;
    t->free_after_frame = s_frame_counter + 3; /* frames in flight */
    LightLock_Unlock(&s_tex_lock);
}

void plat_gpu_tex_reclaim(void) {
    GMARK("tex_reclaim");
    plat_gpu_sync();
    dt_reap(); /* texdt: the transfers of the records that sync waited for are done */
    LightLock_Lock(&s_tex_lock);
    for (u32 i = 1; i < MAX_TEX; i++) {
        TexSlot* t = &s_tex[i];
        /* copy targets are released by the render thread (reap_targets) */
        if (t->pending_free && t->target == NULL && __atomic_load_n(&t->dt_busy, __ATOMIC_ACQUIRE) == 0) {
            tex_delete_locked(t);
            memset(t, 0, sizeof(*t));
        }
    }
    LightLock_Unlock(&s_tex_lock);
}

uint32_t plat_gpu_tex_read(uint32_t handle, void* rgba8, uint32_t width, uint32_t height) {
    plat_gpu_sync();
    if (handle == 0 || handle >= MAX_TEX || !s_tex[handle].live) {
        return 0;
    }
    C3D_Tex* tex = &s_tex[handle].tex;
    u32 tw = tex->width, th = tex->height;
    if (width > tw) width = tw;
    if (height > th) height = th;
    if (tex->fmt != GPU_RGBA8 && tex->fmt != GPU_RGB565) {
        PLOG_W("gpu: read of a texture in format %d (only RGBA8 and RGB565 copy targets are read)", (int)tex->fmt);
        return 0;
    }
    const int is565 = tex->fmt == GPU_RGB565;
    const u32 bpp = is565 ? 2u : 4u;
    const u32 xf = is565 ? GX_TRANSFER_FMT_RGB565 : GX_TRANSFER_FMT_RGBA8;
    /* The GPU wrote this texture: a display transfer copies it to linear
     * memory and untiles it, and the CPU reads that after invalidating its
     * cache (a direct read could see stale cache lines on the console, and
     * VRAM is not kept current in Azahar). plat_gpu_sync above waited for the GPU (gpufence) and the render
     * thread is idle, outside a frame, so plat_gpu_xfer_sync runs the transfer now and waits for it. */
    u8* src = (u8*)linearAlloc(tw * th * bpp);
    if (src == NULL) {
        PLOG_W("gpu: no linear memory to read a %lux%lu texture", (unsigned long)tw, (unsigned long)th);
        return 0;
    }
    GSPGPU_InvalidateDataCache(src, tw * th * bpp);
    if (!plat_gpu_xfer_sync(0, (u32*)tex->data, GX_BUFFER_DIM(tw, th), (u32*)src, GX_BUFFER_DIM(tw, th), 0,
                            GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |
                                GX_TRANSFER_IN_FORMAT(xf) | GX_TRANSFER_OUT_FORMAT(xf) |
                                GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))) {
        linearFree(src); /* a GPU reset came first */
        return 0;
    }
    GSPGPU_InvalidateDataCache(src, tw * th * bpp);
    u8* out = rgba8;
    for (u32 y = 0; y < height; y++) {
        u32 my = th - 1 - y;
        for (u32 x = 0; x < width; x++) {
            u8* p = out + (y * width + x) * 4;
            if (is565) {
                u32 v = ((const u16*)src)[my * tw + x];
                p[0] = (u8)((v >> 11) * 255u / 31u);
                p[1] = (u8)((v >> 5 & 63u) * 255u / 63u);
                p[2] = (u8)((v & 31u) * 255u / 31u);
                p[3] = 255;
            } else {
                u32 v = ((const u32*)src)[my * tw + x];
                p[0] = (u8)(v >> 24);
                p[1] = (u8)(v >> 16);
                p[2] = (u8)(v >> 8);
                p[3] = (u8)v;
            }
        }
    }
    linearFree(src);
    return width * height * 4;
}

/* ---- Replay (render thread) ---- */

static int s_scissor_empty;   /* the last apply_state set an empty scissor: draws are skipped */
static int s_scissor_gx[4];   /* that scissor, x0 y0 x1 y1 */
static int scissor_rect(const PlatGpuState* st, int out[4]);
static void scissor_skip_log(void) {
    static u32 s_logged;
    if (s_logged++ == 0) {
        PLOG_W("gpu: empty scissor (x0 %d y0 %d x1 %d y1 %d): draws skipped", s_scissor_gx[0], s_scissor_gx[1],
               s_scissor_gx[2], s_scissor_gx[3]);
    }
}

/* Switch gxdirect (stage 3, PORT_3DS_GX_PERF.md): 0 off; 1 the replay writes the shader path's PICA words itself
 * (gxdirect section below); 2 as 1, and every word is also built through citro3d and compared. With it on, the
 * setters below make words that depend only on the state (`det`): a register the state leaves unused (the fog colour
 * with fog off, the blend factors under a logic op, the logic op under blending) gets a fixed value instead of the
 * value set last. */
static int s_direct;

/* apply_state in three classes. The order of citro3d's setters does not change what C3Di_UpdateContext emits: it
 * writes the dirty groups in its own fixed order. */
static void apply_tev(const PlatGpuState* st, int det) {
    for (int i = 0; i < 6; i++) {
        C3D_TexEnv* env = C3D_GetTexEnv(i);
        C3D_TexEnvInit(env);
        if (i < st->num_stages) {
            const PlatGpuTevStage* s = &st->stages[i];
            env->srcRgb = s->src_rgb;
            env->srcAlpha = s->src_alpha;
            env->opRgb = s->op_rgb;
            env->opAlpha = s->op_alpha;
            env->funcRgb = s->func_rgb;
            env->funcAlpha = s->func_alpha;
            env->scaleRgb = s->scale_rgb;
            env->scaleAlpha = s->scale_alpha;
            env->color = s->constant;
        }
    }
    C3D_TexEnvBufUpdate(C3D_RGB, st->buffer_input_rgb & 0xF);
    C3D_TexEnvBufUpdate(C3D_Alpha, st->buffer_input_alpha & 0xF);
    C3D_TexEnvBufColor(st->buffer_color);
    /* the fog mode and colour are in the texture-environment buffer group (GPUREG_TEXENV_UPDATE_BUFFER) */
    C3D_FogGasMode(st->fog_enable ? GPU_FOG : GPU_NO_FOG, GPU_PLAIN_DENSITY, false);
    if (st->fog_enable || det) {
        C3D_FogColor(st->fog_enable ? st->fog_color : 0);
    }
}

/* The texture objects' sampler fields (inline setters, no citro3d state) and the object each unit binds. */
static void tex_prepare(const PlatGpuState* st, C3D_Tex* t_out[3]) {
    for (int u = 0; u < 3; u++) {
        const PlatGpuTexUnit* tu = &st->tex[u];
        if (tu->handle == 0 || tu->handle >= MAX_TEX || !s_tex[tu->handle].tex.data) {
            t_out[u] = &s_blank_tex;
            continue;
        }
        C3D_Tex* t = &s_tex[tu->handle].tex;
        C3D_TexSetFilter(t, tu->mag_linear ? GPU_LINEAR : GPU_NEAREST, tu->min_linear ? GPU_LINEAR : GPU_NEAREST);
        C3D_TexSetFilterMipmap(t, tu->mip_linear && t->maxLevel != 0 ? GPU_LINEAR : GPU_NEAREST);
        C3D_TexSetLodBias(t, tu->lod_bias);
        C3D_TexSetWrap(t, (GPU_TEXTURE_WRAP_PARAM)tu->wrap_s, (GPU_TEXTURE_WRAP_PARAM)tu->wrap_t);
        t->param = (t->param & ~GPU_TEXTURE_MODE(7)) |
                   GPU_TEXTURE_MODE(u == 0 && tu->proj ? GPU_TEX_PROJECTION : GPU_TEX_2D);
        t_out[u] = t;
    }
}

static void tex_bind3(C3D_Tex* const t[3]) {
    for (int u = 0; u < 3; u++) {
        C3D_TexBind(u, t[u]);
    }
}

static void apply_pix(const PlatGpuState* st, int det) {
    C3D_AlphaTest(st->alpha_test_enable, (GPU_TESTFUNC)st->alpha_test_func, st->alpha_test_ref);
    if (det) {
        /* both the blend and the logic-op fields get a value; the second call below picks the mode */
        if (st->blend_mode == 2) {
            C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
        } else {
            C3D_ColorLogicOp(GPU_LOGICOP_COPY);
        }
    }
    if (st->blend_mode == 1) {
        C3D_AlphaBlend((GPU_BLENDEQUATION)st->blend_eq_rgb, (GPU_BLENDEQUATION)st->blend_eq_alpha,
                       (GPU_BLENDFACTOR)st->blend_src_rgb, (GPU_BLENDFACTOR)st->blend_dst_rgb,
                       (GPU_BLENDFACTOR)st->blend_src_alpha, (GPU_BLENDFACTOR)st->blend_dst_alpha);
    } else if (st->blend_mode == 2) {
        C3D_ColorLogicOp((GPU_LOGICOP)st->logic_op);
    } else {
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    }
    u32 mask = (st->color_write & 0xF) | (st->depth_write ? GPU_WRITE_DEPTH : 0);
    C3D_DepthTest(st->depth_test || st->depth_write, (GPU_TESTFUNC)(st->depth_test ? st->depth_func : GPU_ALWAYS),
                  (GPU_WRITEMASK)mask);
    C3D_CullFace(GPU_CULL_NONE);
    /* window depth = far + (z/w) * (far - near), z/w in [-1, 0] as on GX */
    float zrange = st->depth_far - st->depth_near;
    C3D_DepthMap(true, zrange, st->depth_far); /* PICA: depth = scale * z/w + offset */
    float tx, ty, tw, th;
    efb_to_target_rect(st->viewport_x, st->viewport_y, st->viewport_w, st->viewport_h, &tx, &ty, &tw, &th);
    if (tx < 0) tx = 0;
    if (ty < 0) ty = 0;
    if (tw >= 1 && th >= 1) {
        C3D_SetViewport((u32)tx, (u32)ty, (u32)tw, (u32)th);
    }
    int sc[4];
    s_scissor_empty = scissor_rect(st, sc);
    if (!s_scissor_empty) {
        C3D_SetScissor(GPU_SCISSOR_NORMAL, (u32)sc[0], (u32)sc[1], (u32)sc[2], (u32)sc[3]);
    } else if (det) {
        /* draws are skipped; the scissor words still get fixed values (C3D_SetViewport above left the mode off and
         * the corners as set last). Mode off, corners 0. */
        C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, 1, 1);
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    }
}

/* The state's scissor in target pixels (x0 y0 x1 y1, end exclusive), clamped to the target region; 1 when empty. */
static int scissor_rect(const PlatGpuState* st, int out[4]) {
    float sx, sy, sw, sh;
    efb_to_target_rect(st->scissor_x0, st->scissor_y0, (float)(st->scissor_x1 - st->scissor_x0),
                       (float)(st->scissor_y1 - st->scissor_y0), &sx, &sy, &sw, &sh);
    /* clamp to the target region; start floors, end ceils */
    float cx0 = sx < 0 ? 0 : sx > REGION_W ? REGION_W : sx;
    float cy0 = sy < s_clip_y0 ? s_clip_y0 : sy > s_clip_y1 ? s_clip_y1 : sy;
    float cx1 = sx + sw < 0 ? 0 : sx + sw > REGION_W ? REGION_W : sx + sw;
    float cy1 = sy + sh < s_clip_y0 ? s_clip_y0 : sy + sh > s_clip_y1 ? s_clip_y1 : sy + sh;
    int x0 = (int)cx0, y0 = (int)cy0, x1 = (int)cx1, y1 = (int)cy1;
    x1 += (float)x1 < cx1;
    y1 += (float)y1 < cy1;
    s_scissor_gx[0] = x0;
    s_scissor_gx[1] = y0;
    s_scissor_gx[2] = x1;
    s_scissor_gx[3] = y1;
    out[0] = x0;
    out[1] = y0;
    out[2] = x1;
    out[3] = y1;
    return x1 <= x0 || y1 <= y0;
}

static void apply_state(const PlatGpuState* st) {
    int det = s_direct != 0;
    C3D_Tex* t[3];
    apply_tev(st, det);
    tex_prepare(st, t);
    tex_bind3(t);
    apply_pix(st, det);
}

static void draw_rect_quad(Record* r, u16 x, u16 y, u16 w, u16 h, u32 rgba, u32 depth24, int color, int depth) {
    /* A clear: a screen quad at the clear depth with every test off. */
    (void)r;
    float fx = x, fw = w;
    if (s_wide_pad > 0.0f && x == 0 && w >= 608) {
        /* wide modes: a full-width clear also clears the columns added at the sides */
        fx = -s_wide_pad;
        fw = (float)w + 2.0f * s_wide_pad;
    } else if (s_efbpack && x + w > (int)((float)s_clip_y1 / s_nk_x) - EFB_X_OFFSET) {
        /* efbpack: the clear runs without a scissor; it stays in the allocated rows (EFB x < 616) */
        int wmax = (int)((float)s_clip_y1 / s_nk_x) - EFB_X_OFFSET - x;
        if (wmax <= 0) {
            return;
        }
        w = (u16)wmax;
        fw = w;
    }
    C3D_TexEnv* env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_Both, GPU_CONSTANT, GPU_CONSTANT, GPU_CONSTANT);
    C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    env->color = rgba;
    for (int i = 1; i < 6; i++) {
        C3D_TexEnvInit(C3D_GetTexEnv(i));
    }
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C3D_FogGasMode(GPU_NO_FOG, GPU_PLAIN_DENSITY, false);
    C3D_DepthTest(true, GPU_ALWAYS, (GPU_WRITEMASK)((color ? GPU_WRITE_COLOR : 0) | (depth ? GPU_WRITE_DEPTH : 0)));
    C3D_DepthMap(true, -1.0f, 0.0f);
    float tx, ty, tw, th;
    efb_to_target_rect(fx, y, fw, h, &tx, &ty, &tw, &th);
    C3D_SetViewport((u32)tx, (u32)ty, (u32)tw, (u32)th);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    float z = -(float)(depth24 & 0xFFFFFF) / 16777215.0f; /* depth = -z */
    C3D_ImmDrawBegin(GPU_TRIANGLE_STRIP);
    const float c[4][2] = {{-1, 1}, {1, 1}, {-1, -1}, {1, -1}};
    for (int i = 0; i < 4; i++) {
        C3D_ImmSendAttrib(c[i][0], c[i][1], z, 1.0f);
        C3D_ImmSendAttrib(255, 255, 255, 255);
        C3D_ImmSendAttrib(0, 0, 0, 1);
        C3D_ImmSendAttrib(0, 0, 0, 1);
        C3D_ImmSendAttrib(0, 0, 0, 1);
    }
    C3D_ImmDrawEnd();
}

/* EFB rectangle -> copy texture, through a textured quad that samples the
 * EFB render target (its color buffer is a texture in VRAM). */
static C3D_Tex s_efb_tex;

/* One pass of a copy: the quad into `target`, whose viewport is vp_w x vp_h
 * texels and holds rows r0.. of the copy texture (0 and the whole texture for
 * a copy target in VRAM; a strip for the scratch target). */
static void copy_pass(C3D_RenderTarget* target, u32 vp_w, u32 vp_h, u32 r0, u16 x, u16 y, u16 w, u16 h, u32 dst_w,
                      u32 dst_h) {
    s_cen.copy_passes++;
    C3D_FrameDrawOn(target);
    C3D_TexEnv* env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    for (int i = 1; i < 6; i++) {
        C3D_TexEnvInit(C3D_GetTexEnv(i));
    }
    C3D_TexSetFilter(&s_efb_tex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexBind(0, &s_efb_tex);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_FogGasMode(GPU_NO_FOG, GPU_PLAIN_DENSITY, false);
    C3D_SetViewport(0, 0, vp_w, vp_h);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    /* The copy texture holds the rectangle upright in GX texture space:
     * texel (s, t) of the dw x dh image is EFB pixel (x + s * w, y + t * h). */
    float fx = (float)dst_w / vp_w;
    float tx, ty, tw, th;
    efb_to_target_rect(x, y, w, h, &tx, &ty, &tw, &th);
    float u0 = tx / s_efb_tex.width, u1 = (tx + tw) / s_efb_tex.width;
    float v0 = (ty + VIEW_V0) / s_efb_tex.height, v1 = (ty + th + VIEW_V0) / s_efb_tex.height;
    /* corners: GX (s, t) = (0,0) (1,0) (0,1) (1,1) -> EFB corners -> target uv */
    float cx[4] = {0, 1, 0, 1}, cy[4] = {0, 0, 1, 1};
    C3D_FVUnifSet(GPU_VERTEX_SHADER, s_uloc_rot0, 1, 0, 0, 0);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, s_uloc_rot1, 0, 1, 0, 0);
    C3D_ImmDrawBegin(GPU_TRIANGLE_STRIP);
    for (int i = 0; i < 4; i++) {
        float ex = cx[i], ey = cy[i]; /* in the copied rect, 0..1 */
        float ttx, tty, dummy0, dummy1;
        efb_to_target_rect(x + ex * w, y + ey * h, 0, 0, &ttx, &tty, &dummy0, &dummy1);
        float u = ttx / s_efb_tex.width, v = (tty + VIEW_V0) / s_efb_tex.height; /* viewport pixel -> texel (see present) */
        (void)u0;
        (void)u1;
        (void)v0;
        (void)v1;
        /* destination: GX t = 0 is the texture's last memory row, which is
         * viewport y = 0 (clip y = -1); the image fills the first dst_h
         * viewport rows */
        float px = -1.0f + 2.0f * ex * fx;
        float py = -1.0f + 2.0f * (ey * (float)dst_h - (float)r0) / (float)vp_h;
        C3D_ImmSendAttrib(px, py, -0.5f, 1.0f);
        C3D_ImmSendAttrib(255, 255, 255, 255);
        C3D_ImmSendAttrib(u, v, 0, 1);
        C3D_ImmSendAttrib(0, 0, 0, 1);
        C3D_ImmSendAttrib(0, 0, 0, 1);
    }
    C3D_ImmDrawEnd();
    rot_uniforms();
    C3D_FrameDrawOn(s_efb);
}

/* The VRAM scratch target of the strip copies: one block of VRAM seen as a
 * render target per (width, format), as many rows as it holds. */
typedef struct {
    u16 width, rows;
    u8 fmt;
    C3D_Tex tex;
    C3D_RenderTarget* target;
} Scratch;
static Scratch s_scratch[32];
static u32 s_scratch_n;

static Scratch* scratch_get(u32 width, u32 fmt) {
    for (u32 i = 0; i < s_scratch_n; i++) {
        if (s_scratch[i].width == width && s_scratch[i].fmt == fmt) {
            return &s_scratch[i];
        }
    }
    u32 bpp = fmt == GPU_RGBA8 ? 4 : 2;
    u32 rows = (SCRATCH_BYTES / (width * bpp)) & ~7u;
    if (rows > 512) {
        rows = 512;
    }
    if (s_scratch_mem == NULL || s_scratch_n >= sizeof(s_scratch) / sizeof(s_scratch[0]) || rows < 8 ||
        (fmt != GPU_RGBA8 && fmt != GPU_RGB565 && fmt != GPU_RGBA5551 && fmt != GPU_RGBA4)) {
        return NULL;
    }
    Scratch* sc = &s_scratch[s_scratch_n];
    memset(sc, 0, sizeof(*sc));
    sc->tex.data = s_scratch_mem;
    sc->tex.fmt = (GPU_TEXCOLOR)fmt;
    sc->tex.width = (u16)width;
    sc->tex.height = (u16)rows;
    sc->tex.size = width * rows * bpp;
    sc->target = C3D_RenderTargetCreateFromTex(&sc->tex, GPU_TEXFACE_2D, 0, -1);
    if (sc->target == NULL) {
        return NULL;
    }
    sc->width = (u16)width;
    sc->rows = (u16)rows;
    sc->fmt = (u8)fmt;
    s_scratch_n++;
    return sc;
}

/* Render thread, inside a record's C3D frame: runs the GX queue so far to its end (C3D_FrameEnd queues it,
 * C3D_FrameBegin waits until every entry's completion interrupt came) and opens the frame again. It never presents:
 * the screen targets are unlinked around it, so C3D_FrameEnd transfers and swaps nothing (in the stereo right eye's
 * tail the left eye's target was already drawn this frame and was shown half done), and linked again with their
 * `used` flag kept for the record's own C3D_FrameEnd. */
static C3D_RenderTarget* s_screen; /* (defined with present below) */
static void mid_frame_drain(void) {
    C3D_RenderTarget* t[2] = {s_screen, stereo_eye_target(1)};
    int was[2];
    for (int i = 0; i < 2; i++) {
        was[i] = t[i] != NULL && t[i]->linked && (i == 0 || t[1] != t[0]);
        if (was[i]) {
            C3D_RenderTargetSetOutput(NULL, t[i]->screen, t[i]->side, 0);
        }
    }
    RPHASE(7);
    gpudump_note();
    hangloc_end();
    frame_end();
    RPHASE(1);
    C3D_FrameBegin(0);
    dead_park();
    s_cen.begins++;
    s_cen.drains++;
    hangloc_begin(0);
    for (int i = 0; i < 2; i++) {
        if (was[i]) {
            C3D_RenderTargetSetOutput(t[i], t[i]->screen, t[i]->side, t[i]->transferFlags);
        }
    }
    C3D_BindProgram(&s_prog);
    C3D_SetAttrInfo(&s_attr);
    s_gx_entries = 0;
    s_scratch_pending = 0;
}

static void copy_to_texture(u16 x, u16 y, u16 w, u16 h, u32 handle, u32 dst_w, u32 dst_h) {
    if (handle == 0 || handle >= MAX_TEX) {
        return;
    }
    TexSlot* slot = &s_tex[handle];
    /* The copy fills the whole power-of-two texture, stretched as gx_tex.c resamples a loaded texture: a
     * draw's texture coordinates are fractions of the GX size (608 x 480 is a 1024 x 512 texture here),
     * and an image kept at 1:1 in the corner came out magnified, black beyond its edge (the pause menu). */
    if (s_copy_full) {
        dst_w = slot->tex.width;
        dst_h = slot->tex.height;
    }
    if (slot->via_scratch) {
        /* Strips: the copy is rendered R rows at a time into the scratch target, and each strip is copied
         * (a raw memory copy, both are in the PICA's tiled layout) to its place in the linear texture. Memory
         * tile row 0 is the top of the image (viewport y = H - 1), so the strip of viewport rows r0.. goes to
         * tile rows counted from the end. */
        static int s_warned;
        Scratch* sc = scratch_get(slot->tex.width, slot->tex.fmt);
        u32 th = slot->tex.height, lmax = (dst_h + 7) & ~7u;
        if (lmax > th) {
            lmax = th;
        }
        u32 nstrips = sc ? (lmax + sc->rows - 1) / sc->rows : 0;

        if (sc == NULL) {
            if (!s_warned) {
                s_warned = 1;
                PLOG_E("gpu: copy target %lu (%lux%lu) cannot be filled: no scratch target", (unsigned long)handle,
                       (unsigned long)slot->tex.width, (unsigned long)th);
            }
            return;
        }
        u32 bpp = slot->tex.fmt == GPU_RGBA8 ? 4 : 2;
        u32 rowbytes = slot->tex.width * 8 * bpp; /* one tile row */
        for (u32 r0 = 0; r0 < lmax; r0 += sc->rows) {
            u32 n = lmax - r0 < sc->rows ? lmax - r0 : sc->rows;
            int last_in_screen = s_scratch_in_screen && r0 + sc->rows >= lmax; /* efbpack: one more entry (the clear) */
            if (s_scratch_pending || s_gx_entries + 2 + last_in_screen > 24) {
                /* The scratch is drawn again only after the last strip's TextureCopy has read it, and the GX queue
                 * (32 entries) has room: the queue so far runs to its end first (mid_frame_drain). */
                if (s_gx_entries + 2 + last_in_screen > 24) {
                    PLOG_I("gpu: copy target %lu (%lux%lu) needs %lu strips: GX queue full at strip row %lu, drained",
                           (unsigned long)handle, (unsigned long)slot->tex.width, (unsigned long)th,
                           (unsigned long)nstrips, (unsigned long)r0);
                }
                mid_frame_drain();
                RPHASE(6);
            }
            copy_pass(sc->target, slot->tex.width, sc->rows, r0, x, y, w, h, dst_w, dst_h);
            {
                u16 nb = ((const gxCmdQueue_s*)(const void*)__C3D_Context)->numEntries;
                C3D_FrameSplit(GX_CMDLIST_FLUSH);
                s_cen.splits++;
                hangloc_split_note(nb);
            }
            u8* src = (u8*)sc->tex.data + ((sc->rows - n) / 8) * rowbytes;
            u8* dst = (u8*)slot->tex.data + ((th - r0 - n) / 8) * rowbytes;
            u32 bytes = (n / 8) * rowbytes;
            GX_TextureCopy((u32*)src, GX_BUFFER_DIM(bytes, 0), (u32*)dst, GX_BUFFER_DIM(bytes, 0), bytes, 8);
            s_cen.tcopies++;
            s_gx_entries += 2;
            s_scratch_pending = 1;
        }
        if (s_scratch_in_screen) {
            /* efbpack: the scratch is the screen target's memory (the present draws only the picture): its black
             * bars again, in the GX queue after the last strip's copy and before the present */
            C3D_RenderTargetClear(s_screen, C3D_CLEAR_COLOR, 0, 0);
            s_gx_entries += 1;
        }
        C3D_FrameDrawOn(s_efb);
        return;
    }
    if (slot->target == NULL) {
        slot->target = C3D_RenderTargetCreateFromTex(&slot->tex, GPU_TEXFACE_2D, 0, -1);
        if (slot->target == NULL) {
            PLOG_E("gpu: copy target %lu cannot be rendered to", (unsigned long)handle);
            return;
        }
    }
    copy_pass(slot->target, slot->tex.width, slot->tex.height, 0, x, y, w, h, dst_w, dst_h);
}

static void take_shot(const Record* r);
static u32 s_shot_due;
static void capture_efb(const Record* r, const char* path);
static char s_named_path[48];
static int s_named_shot; /* plat_gpu_shot: the next record submitted with a present takes s_named_path */

/* The top screen's render target (s_screen, declared with the copy scratch), linked to the framebuffer: citro3d
 * transfers it and swaps at C3D_FrameEnd. */
#define SCREEN_TRANSFER_FLAGS                                                                                        \
    (GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |                                 \
     GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGB8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) |                    \
     GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))

static void efb_point(float x, float y, float* tx, float* ty) {
    float tw, th;
    efb_to_target_rect(x, y, 0, 0, tx, ty, &tw, &th);
}

/* Present: the shown part of the EFB target (480x800, rotated as the
 * screen) drawn into the 240x400 screen target as one textured quad. The
 * bilinear sample at each screen pixel's centre falls on the corner shared
 * by its four EFB pixels, so the halving averages them. (A display
 * transfer of the EFB into a linear buffer followed by a TextureCopy into
 * the framebuffer came out with only its first quarter in Azahar.) */
static void present_to(C3D_RenderTarget* screen, int cap);
static void present(C3D_RenderTarget* screen) { present_to(screen, 0); }
/* cap (gxsubmit's block capture, outside a citro3d frame): C3D_FrameDrawOn's two setters instead of it (it does nothing
 * outside a frame), and the rotation rows are left for the next frame's head block, as citro3d leaves them pending */
static void present_to(C3D_RenderTarget* screen, int cap) {
    if (cap) {
        C3D_SetFrameBuf(&screen->frameBuf);
        C3D_SetViewport(0, 0, screen->frameBuf.width, screen->frameBuf.height);
    } else {
        s_cen.presents++;
        C3D_FrameDrawOn(screen);
    }
    C3D_TexEnv* env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    for (int i = 1; i < 6; i++) {
        C3D_TexEnvInit(C3D_GetTexEnv(i));
    }
    C3D_TexSetFilter(&s_efb_tex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexBind(0, &s_efb_tex);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_FogGasMode(GPU_NO_FOG, GPU_PLAIN_DENSITY, false);
    C3D_SetViewport(0, 0, 240, 400);
    if (s_efbpack && s_wide_pad == 0.0f) {
        /* the same quad and texel coordinates as efbpack=0, written only over the picture (screen rows 48..351
         * show EFB rows 96..703); the bars stay as the screen target was cleared (black, as the EFB's bar rows).
         * The wide modes allocate and show the whole region. */
        const float fr = 400.0f / (float)REGION_H; /* target rows -> screen rows */
        C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, (u32)(((float)REGION_H - (EFB_X_OFFSET + 608) * s_nk_x) * fr), 240,
                       (u32)(((float)REGION_H - EFB_X_OFFSET * s_nk_x) * fr));
    } else {
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    }
    C3D_FVUnifSet(GPU_VERTEX_SHADER, s_uloc_rot0, 1, 0, 0, 0);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, s_uloc_rot1, 0, 1, 0, 0);
    /* Viewport y counts up from the last memory row (as GL's), and texel
     * v = 1 - row / height with row the memory row: viewport pixel (x, y)
     * of a target is texel (x / width, y / height). The screen target's
     * viewport y runs right to left on the display, the EFB's left to
     * right (efb_to_target_rect), so screen viewport pixel (sx, sy) shows
     * EFB viewport pixel (2 sx, REGION_H - 2 sy). Checked with gputest. */
    const float u1 = (float)REGION_W / TARGET_W, v1 = (float)(REGION_H + VIEW_V0) / VIEW_H, v0 = (float)VIEW_V0 / VIEW_H;
    /* with efb608 the picture covers the middle REGION_H / 2 of the 400 screen columns; the screen targets are cleared to
     * black once at their creation and the quad never draws the bars */
    const float k = (float)REGION_H / (800.0f * s_nk_x);
    const float c[4][4] = {{-1, -k, 0, v1}, {1, -k, u1, v1}, {-1, k, 0, v0}, {1, k, u1, v0}};
    C3D_ImmDrawBegin(GPU_TRIANGLE_STRIP);
    for (int i = 0; i < 4; i++) {
        C3D_ImmSendAttrib(c[i][0], c[i][1], -0.5f, 1.0f);
        C3D_ImmSendAttrib(255, 255, 255, 255);
        C3D_ImmSendAttrib(c[i][2], c[i][3], 0, 1);
        C3D_ImmSendAttrib(0, 0, 0, 1);
        C3D_ImmSendAttrib(0, 0, 0, 1);
    }
    C3D_ImmDrawEnd();
    if (!cap) {
        rot_uniforms();
    }
}

/* ---- Shader path replay (render thread) ---- */

/* The screen rotation's x and y rows (as rot_uniforms). */
static void rot_rows(float r0[4], float r1[4]) {
    static const float rows[4][2][4] = {
        {{0, 1, 0, 0}, {1, 0, 0, 0}},
        {{0, -1, 0, 0}, {1, 0, 0, 0}},
        {{0, 1, 0, 0}, {-1, 0, 0, 0}},
        {{0, -1, 0, 0}, {-1, 0, 0, 0}},
    };
    memcpy(r0, rows[s_rot][0], 16);
    memcpy(r1, rows[s_rot][1], 16);
}

/* The shader-path uniforms as last set in this record's replay (bit patterns): a value equal to the one in
 * force is not set again, so citro3d uploads only the rows that changed. Only vsh_apply_* write these rows;
 * the cache is cleared at the start of every record. */
typedef struct {
    u32 unif[96][4]; /* as last set (bit patterns, x y z w) */
    u32 val[96][4];  /* gxdirect, gxonehop: the values in citro3d's order (w, z, y, x: C3D_FVec) */
    u32 pend[3];     /* gxdirect, gxonehop: the rows not yet written to the GPU */
    u32 valid[3];    /* gxonehop: the rows set since the record's start (a stereo mark writes them again) */
    int direct;      /* rows go to pend (else C3D_FVUnifSet) */
} VUnif;
static VUnif s_vr; /* the render thread's */
static VUnif s_vg; /* gxonehop: the recording thread's */
static int s_urow = 1; /* switch gxurow (default 1); 0 sets every uniform row every time (hardware bisect) */
static void vunif_reset_u(VUnif* u) {
    memset(u->unif, 0xFF, sizeof(u->unif));
    u->valid[0] = u->valid[1] = u->valid[2] = 0;
}
static void vunif_reset(void) { vunif_reset_u(&s_vr); }
#define s_vpend (s_vr.pend)
#define s_vval (s_vr.val)
static int s_c3d_unif = 1; /* gxdirect: citro3d may hold dirty uniforms or fixed attributes its flags do not show */
static inline void vunif_u(VUnif* u, int id, float x, float y, float z, float w) {
    if (id < 0 || id >= 96) {
        return;
    }
    /* the one f32 -> f24 rule (pica_f24_val): the cache compares, and every path writes, the shader's own values */
    x = pica_f24_val(x);
    y = pica_f24_val(y);
    z = pica_f24_val(z);
    w = pica_f24_val(w);
    /* the row's four bit patterns, compared and stored as words (no libc memcmp/memcpy call per row) */
    u32 b0, b1, b2, b3;
    memcpy(&b0, &x, 4);
    memcpy(&b1, &y, 4);
    memcpy(&b2, &z, 4);
    memcpy(&b3, &w, 4);
    u32* d = u->unif[id];
    if (s_urow && d[0] == b0 && d[1] == b1 && d[2] == b2 && d[3] == b3) {
        return;
    }
    d[0] = b0;
    d[1] = b1;
    d[2] = b2;
    d[3] = b3;
    if (u->direct) {
        u32* q = u->val[id]; /* {w, z, y, x} */
        q[0] = b3;
        q[1] = b2;
        q[2] = b1;
        q[3] = b0;
        u->pend[id >> 5] |= 1u << (id & 31);
        u->valid[id >> 5] |= 1u << (id & 31);
        return;
    }
    C3D_FVUnifSet(GPU_VERTEX_SHADER, id, x, y, z, w);
}
#define vunif(id, x, y, z, w) vunif_u(u, id, x, y, z, w)

/* Uniforms of a CMD_VSH_CONST. The clip rows come unrotated; the rotation
 * rows hold only 0 and +-1, so composing them on the CPU is exact (a row is
 * picked and maybe negated). A second eye pass would compose its clip-space
 * offset here too, from the same record. */
static void vsh_const_rows_m(VUnif* u, const PlatGpuVshConst* c, u32 mask);
static void vsh_const_rows(VUnif* u, const PlatGpuVshConst* c) { vsh_const_rows_m(u, c, PLAT_VSH_R_ALL); }
/* A unit whose s and t rows are zero and whose q row is (0, 0, 0, 1) makes (0, 0, 0, 1) from any vertex, so the entry
 * need not run it. The post-transform rows (postf.w) keep every unit live. */
static int vsh_unit_dead(const PlatGpuVshConst* c, int u) {
    if (c->postf[3] != 0.0f) {
        return 0;
    }
    const float* r = c->tex[3 * u];
    return r[0] == 0.0f && r[1] == 0.0f && r[2] == 0.0f && r[3] == 0.0f && r[4] == 0.0f && r[5] == 0.0f &&
           r[6] == 0.0f && r[7] == 0.0f && r[8] == 0.0f && r[9] == 0.0f && r[10] == 0.0f && r[11] == 1.0f;
}

/* The shader's draw bools of a uniform block, as bits: 0 lit, 1..3 texture unit 0..2 does work (always, for `main`) */
static s32 vsh_bool_bits(const PlatGpuVshConst* c) { return ((c->flags & PLAT_VSH_LIT) != 0 ? 1 : 0) | 0xE; }

/* The entry (0 ent0 none, 1 ent1 unit 0, 2 ent3 units 0-1, 3 ent7 all) that covers the units that work; a unit
 * that runs on dead rows gives (0, 0, 0, 1), as a skipped one does */
static s32 vsh_ent_of(const PlatGpuVshConst* c) {
    u32 m = 0;
    for (int u = 0; u < 3; u++) {
        m |= (u32)!vsh_unit_dead(c, u) << u;
    }
    return m == 0 ? 0 : m == 1 ? 1 : (m & ~3u) == 0 ? 2 : 3;
}

/* citro3d's bool b (location loc) when it differs, or always without gxdirect */
static void vsh_bool_set(int loc, int on) {
    if (loc < 0) {
        return;
    }
    if (!s_direct || ((C3D_BoolUnifs[GPU_VERTEX_SHADER] >> (loc - 0x68) & 1) != 0) != (on != 0)) {
        C3D_BoolUnifSet(GPU_VERTEX_SHADER, loc, on != 0);
        s_c3d_unif = 1;
    }
}

static void vsh_bools_apply(s32 bits) {
    vsh_bool_set(s_uloc_lit, bits & 1);
    for (int u = 0; u < 3; u++) {
        vsh_bool_set(s_uloc_tg[u], bits >> (1 + u) & 1);
    }
}

static void vsh_apply_const(const PlatGpuVshConst* c) {
    vsh_const_rows(&s_vr, c);
    if (s_uloc_lit >= 0) {
        /* gxdirect: only a change dirties citro3d (a dirty uniform costs a C3Di_UpdateContext before the next draw) */
        vsh_bools_apply(vsh_bool_bits(c));
    }
}

static void vsh_const_rows_m(VUnif* u, const PlatGpuVshConst* c, u32 mask) {
    /* each rotation row holds one +-1 and zeros (rot_rows): the row is 0.0f + (+-1 * a clip row), which the
     * general sum below the old loop made, term for term */
    static int s_rr_rot = -1, s_rr_i[2];
    static float s_rr_s[2];
    if (s_rr_rot != s_rot) {
        float r[2][4];
        rot_rows(r[0], r[1]);
        for (int k = 0; k < 2; k++) {
            for (int i = 0; i < 4; i++) {
                if (r[k][i] != 0.0f) {
                    s_rr_i[k] = i;
                    s_rr_s[k] = r[k][i];
                }
            }
        }
        s_rr_rot = s_rot;
    }
    if (mask & PLAT_VSH_R_CLIP) {
        for (int k = 0; k < 2; k++) {
            const float* src = c->clip[s_rr_i[k]];
            float sg = s_rr_s[k];
            float row[4];
            for (int j = 0; j < 4; j++) {
                row[j] = 0.0f + sg * src[j];
            }
            vunif(s_uloc_clip + k, row[0], row[1], row[2], row[3]);
        }
        vunif(s_uloc_clip + 2, c->clip[2][0], c->clip[2][1], c->clip[2][2], c->clip[2][3]);
        vunif(s_uloc_clip + 3, c->clip[3][0], c->clip[3][1], c->clip[3][2], c->clip[3][3]);
    }
    if (mask & PLAT_VSH_R_TEX) {
        for (int i = 0; i < 9; i++) {
            vunif(s_uloc_texrow + i, c->tex[i][0], c->tex[i][1], c->tex[i][2], c->tex[i][3]);
        }
    }
    if (mask & PLAT_VSH_R_TGSRC) {
        for (int i = 0; i < 3; i++) {
            vunif(s_uloc_tgsrc + i, c->tgsrc[i][0], c->tgsrc[i][1], c->tgsrc[i][2], c->tgsrc[i][3]);
        }
    }
    if (mask & PLAT_VSH_R_CLR) {
        vunif(s_uloc_clrmix, c->clrmix[0], c->clrmix[1], c->clrmix[2], c->clrmix[3]);
        vunif(s_uloc_matclr, c->matclr[0], c->matclr[1], c->matclr[2], c->matclr[3]);
    }
    if (mask & PLAT_VSH_R_POST) {
        vunif(s_uloc_postf, c->postf[0], c->postf[1], c->postf[2], c->postf[3]);
        if (c->postf[3] != 0.0f) { /* else the shader does not read them */
            for (int i = 0; i < 9; i++) {
                vunif(s_uloc_post + i, c->post[i][0], c->post[i][1], c->post[i][2], c->post[i][3]);
            }
        }
    }
}

/* The light block's rows; returns the light count's int uniform x (n - 1, 0 with none). */
static int vsh_light_rows(VUnif* u, const PlatGpuVshLight* l);
static void vsh_apply_light(const PlatGpuVshLight* l) {
    if (s_uloc_lit < 0) {
        return;
    }
    int x = vsh_light_rows(&s_vr, l);
    u32 iv = IVec_Pack(x, 0, 1, 0);
    if (!s_direct || C3D_IVUnif[GPU_VERTEX_SHADER][s_uloc_lcount - 0x60] != iv) {
        C3D_IVUnifSet(GPU_VERTEX_SHADER, s_uloc_lcount, x, 0, 1, 0);
        s_c3d_unif = 1;
    }
}

static int vsh_light_rows(VUnif* u, const PlatGpuVshLight* l) {
    for (int i = 0; i < 3; i++) {
        vunif(s_uloc_eyerow + i, l->eye[i][0], l->eye[i][1], l->eye[i][2], l->eye[i][3]);
        vunif(s_uloc_nrmrow + i, l->nrm[i][0], l->nrm[i][1], l->nrm[i][2], l->nrm[i][3]);
    }
    vunif(s_uloc_amb, l->amb[0], l->amb[1], l->amb[2], l->amb[3]);
    vunif(s_uloc_dmode, l->dmode[0], l->dmode[1], l->dmode[2], l->dmode[3]);
    vunif(s_uloc_amode, l->amode[0], l->amode[1], l->amode[2], l->amode[3]);
    vunif(s_uloc_ambmix, l->ambmix[0], l->ambmix[1], l->ambmix[2], l->ambmix[3]);
    vunif(s_uloc_lsel, l->lsel[0], l->lsel[1], l->lsel[2], l->lsel[3]);
    u32 n = l->count > PLAT_VSH_LIGHTS ? PLAT_VSH_LIGHTS : l->count;
    /* every w as given (0 in a light block, but the colour's alpha with lit alpha and the matrix palette's rows) */
    for (u32 i = 0; i < (n ? n : 1); i++) {
        vunif(s_uloc_lpos + i, l->light[i].pos[0], l->light[i].pos[1], l->light[i].pos[2], l->light[i].pos[3]);
        vunif(s_uloc_ldir + i, l->light[i].dir[0], l->light[i].dir[1], l->light[i].dir[2], l->light[i].dir[3]);
        vunif(s_uloc_lcol + i, l->light[i].color[0], l->light[i].color[1], l->light[i].color[2],
              l->light[i].color[3]);
        vunif(s_uloc_lka + i, l->light[i].a[0], l->light[i].a[1], l->light[i].a[2], l->light[i].a[3]);
        vunif(s_uloc_lkk + i, l->light[i].k[0], l->light[i].k[1], l->light[i].k[2], l->light[i].k[3]);
    }
    /* the loop runs count + 1 times; with no light it runs once over light 0, which the front end zeroes */
    return n ? (int)n - 1 : 0;
}

static float pow2_neg(u32 k) {
    float f = 1.0f;
    while (k-- > 0) {
        f *= 0.5f;
    }
    return f;
}

static void vsh_scales_rows(VUnif* u, u32 scales) {
    float s = pow2_neg(scales & 0xFF);
    vunif(s_uloc_vscale, s, s, s, 1.0f);
    for (int k = 0; k < 3; k++) {
        u32 b = scales >> (8 + 8 * k) & 0xFF;
        u32 slot = b & 3;
        float w = pow2_neg(b >> 2);
        vunif(s_uloc_texsel + k, slot == 0 ? w : 0.0f, slot == 1 ? w : 0.0f,
                      slot == 2 ? w : 0.0f, 0.0f);
    }
}
static void vsh_apply_scales(u32 scales) { vsh_scales_rows(&s_vr, scales); }
#undef vunif

/* Vertex loaders for a stream layout: position v0, colour v1, slots v2-v4;
 * registers the stream lacks are fixed attributes (0). */
static void vsh_apply_layout(const void* stream, u32 layout, C3D_AttrInfo* ai, C3D_BufInfo* vbi) {
    int32_t off[6];
    u32 nslots = PLAT_VSH_NSLOTS(layout);
    u32 stride = plat_vsh_layout_n(layout & PLAT_VSH_POS_S16, nslots, layout >> 3 & 7, layout & PLAT_VSH_NRM, off);
    /* buffer order: the present attributes sorted by offset */
    int order[6], n = 0;
    for (int a = 0; a < 6; a++) {
        if (off[a] >= 0) {
            int k = n++;
            while (k > 0 && off[order[k - 1]] > off[a]) {
                order[k] = order[k - 1];
                k--;
            }
            order[k] = a;
        }
    }
    AttrInfo_Init(ai);
    for (int i = 0; i < n; i++) {
        int a = order[i];
        if (a == 0) {
            AttrInfo_AddLoader(ai, 0, (layout & PLAT_VSH_POS_S16) ? GPU_SHORT : GPU_FLOAT,
                              (layout & PLAT_VSH_POS_S16) && !plat_vsh_stride_old ? 4 : 3);
        } else if (a == 1) {
            AttrInfo_AddLoader(ai, 1, GPU_UNSIGNED_BYTE, 4);
        } else if (a == 5) {
            AttrInfo_AddLoader(ai, 5, GPU_FLOAT, 3);
        } else {
            AttrInfo_AddLoader(ai, a, (layout & PLAT_VSH_SLOT_S16(a - 2)) ? GPU_SHORT : GPU_FLOAT, 2);
        }
    }
    int fixed[4], fixed_reg[4], nfixed = 0;
    for (int a = 2; a < 6; a++) {
        if (off[a] < 0) {
            fixed_reg[nfixed] = a;
            fixed[nfixed++] = AttrInfo_AddFixed(ai, a);
        }
    }
    BufInfo_Init(vbi);
    BufInfo_Add(vbi, stream, (ptrdiff_t)stride, n, 0x543210ull & ((1ull << (4 * n)) - 1));
    C3D_SetAttrInfo(ai);
    C3D_SetBufInfo(vbi);
    for (int i = 0; i < nfixed; i++) {
        if (fixed[i] >= 0) {
            /* no normal: (0, 0, 1), as the CPU path lights a vertex without one */
            C3D_FixedAttribSet(fixed[i], 0, 0, fixed_reg[i] == 5 ? 1.0f : 0.0f, 0);
        }
    }
    s_c3d_unif = 1; /* fixed attributes */
}

/* GX cull mode -> PICA. GX's front face is counter-clockwise in its clip
 * space (clockwise on the y-down screen); the screen rotation keeps the
 * winding when its determinant is positive (rot 1, 2) and flips it otherwise.
 * The PICA's viewport y runs the other way from the clip y the winding is
 * judged in here, which flips it once more: checked in Azahar (gor_01: with
 * one flip fewer, every map face that looks at the camera was culled). */
static GPU_CULLMODE vsh_cull(u32 cull) {
    if (cull == 0) {
        return GPU_CULL_NONE;
    }
    int flips = s_rot == 1 || s_rot == 2;
    int cull_ccw = (cull == 1) != flips; /* the faces to drop are CCW for the PICA */
    return cull_ccw ? GPU_CULL_FRONT_CCW : GPU_CULL_BACK_CCW;
}

/* Stereo: where the record's 2D tail starts (stereo.h). Everything after the
 * last scene draw or EFB copy is the tail, replayed once per eye on the warped
 * image. TTYD draws its 2D layer (HUD, windows, text) and its fades with
 * perspective cameras, so the projection type does not tell them apart; the
 * viewport's depth range does: camdrv gives the 3D cameras 0-1, the 3D effect
 * cameras 0.2-0.3, the 2D camera 0.1-0.2 and the fade cameras 0-0.1. A draw
 * whose depth range ends at 0.2 or nearer is a screen layer; any other draw is
 * scene, except draws that write neither colour nor depth (camDraw's
 * sysDummyDraw runs for every camera, the debug ones after the 2D layer
 * included). NULL: no scene draw in this record, the frame stays mono. */
#define STEREO_LAYER_FAR 0.2001f
static u8* stereo_split(const Record* r, u32* tail_cmds, u32* tail_zwrites) {
    u8 *p = r->data, *end = r->data + r->used, *split = NULL;
    int scene = 0;
    const PlatGpuState* st = NULL;
    static PlatGpuState ss; /* the state the record's CMD_STATE and deltas give */
    *tail_cmds = *tail_zwrites = 0;
    /* switch stereolog=N: the record's draw order at stereo frames N and N + 300 (S/s scene draw on the CPU/shader
     * path, L/l screen layer draw, C copy, X clear; runs counted) */
    static int s_log = -2;
    static u32 s_nrec;
    if (s_log == -2) {
        s_log = plat_switch_int("stereolog", -1);
    }
    char seq[480];
    u32 nseq = 0, run = 0;
    char last = 0;
    s_nrec++;
    int logit = s_log >= 0 && (s_nrec == (u32)s_log || s_nrec == (u32)s_log + 300);
#define SEQ(c)                                                                                                  \
    do {                                                                                                        \
        if (logit) {                                                                                            \
            if ((c) == last) {                                                                                  \
                run++;                                                                                          \
            } else {                                                                                            \
                if (last && nseq < sizeof(seq) - 12) {                                                          \
                    nseq += (u32)snprintf(seq + nseq, sizeof(seq) - nseq, "%c%lu ", last, (unsigned long)run); \
                }                                                                                               \
                last = (c);                                                                                     \
                run = 1;                                                                                        \
            }                                                                                                   \
        }                                                                                                       \
    } while (0)
    seq[0] = 0;
    while (p < end) {
        CmdHead* h = (CmdHead*)p;
        u8* body = p + sizeof(CmdHead);
        p = body + h->size;
        (*tail_cmds)++;
        if (h->type == CMD_CLEAR) {
            SEQ('X');
        }
        switch (h->type) {
        case CMD_STATE:
            ss = *(const PlatGpuState*)body;
            st = &ss;
            break;
        case CMD_STATE_DELTA:
            if (st != NULL) {
                const u32* d = (const u32*)body;
                for (u32 i = 0; i < d[0]; i++) {
                    ((u32*)&ss)[d[1 + 2 * i]] = d[2 + 2 * i];
                }
            }
            break;
        case CMD_COPY: split = p; *tail_cmds = *tail_zwrites = 0; SEQ('C'); break;
        case CMD_DRAW:
        case CMD_VSH_DRAW:
        case CMD_VSH_DRAWP:
            if (st == NULL || (st->color_write == 0 && !st->depth_write)) {
                break; /* skipped by the replay, or writes nothing (sysDummyDraw, once per camera) */
            }
            if (st->depth_far > STEREO_LAYER_FAR) {
                SEQ(h->type == CMD_DRAW ? 'S' : 's');
                split = p;
                scene = 1;
                *tail_cmds = *tail_zwrites = 0;
            } else {
                SEQ(h->type == CMD_DRAW ? 'L' : 'l');
                *tail_zwrites += st->depth_write != 0;
            }
            break;
        default: break;
        }
    }
    if (logit) {
        SEQ(1);
        PLOG_I("stereolog frame %lu: %s(tail from byte %ld of %lu)", (unsigned long)s_nrec, seq,
               split ? (long)(split - r->data) : -1L, (unsigned long)r->used);
    }
#undef SEQ
    return scene ? split : NULL;
}

/* ---- gxdirect (stage 3): the replay writes the shader path's PICA words itself ----
 *
 * Every word is one citro3d or libctru would write, made by their own encoders:
 *  - a draw: C3D_DrawElements' packet for u16 triangles (citro3d 1.7.1 drawElements.c), built once at start-up with
 *    libctru's GPUCMD_* and patched with the index offset and count;
 *  - uniform rows: what C3D_UpdateUniforms writes for a run of dirty rows (GPUREG_VSH_FLOATUNIFORM_CONFIG, then the
 *    run's data through GPUCMD_AddWrites, which splits runs over 256 words as for citro3d);
 *  - the PICA state in three classes (TEV with fog mode and colour; the texture units; the pixel pipeline with
 *    viewport and scissor) and the attribute setup per (stream, layout): the first time a key is seen, citro3d's
 *    setters run and the words its C3Di_UpdateContext emits for them are captured (the command buffer pointed at a
 *    scratch array), kept with the key, and copied into the command buffer; after that the kept words are copied.
 *    The key is everything the setters read (the texture units' key is the C3D_Tex objects after the sampler
 *    setters), so equal keys give equal words (with the `det` setters, apply_tev/apply_pix).
 * citro3d's own copy of the state then lags behind the GPU. Before the replay goes back to citro3d (a CPU-path draw,
 * a clear, a copy, the stereo warp, the present: C3D_PATH in render_record), the state in force goes through its
 * setters again and every class is marked as not held by the GPU. When C3Di_UpdateContext emits a group on its own,
 * the classes are marked the same way. Blocks are copied: no GPUREG_CMDBUF_JUMP.
 * citro3d internals used: __C3D_Context's flags (word 8) and bufInfo.base_paddr (word 16), checked at start-up, and
 * C3Di_UpdateContext (a global symbol of libcitro3d.a). */
extern u32 __C3D_Context[];
void C3Di_UpdateContext(void);
#define C3DX_FLAGS (__C3D_Context[8])
#define C3DX_BUFBASE (__C3D_Context[16])
#define C3DXF_ACTIVE 0x1u
#define C3DXF_DRAWUSED 0x2u
#define C3DXF_ATTRBUF 0xCu
#define C3DXF_FOGLUT 0x20000u
/* effect, viewport, scissor, texture-environment buffer, texture status, units, stages */
#define C3DXF_CLASS (0x10u | 0x40u | 0x80u | 0x200u | 0x4000u | 0x3800000u | 0xFC000000u)

enum { DC_TEV, DC_TEX, DC_PIX, DC_LAY, DC_N };
#define DK_TEV 28 /* key words: stages .. buffer_color (26), fog enable, fog colour */
#define DK_TEX 18 /* 3 C3D_Tex */
#define DK_PIX 12 /* alpha_test_enable .. color_write (4), scissor_x0 .. depth_far (8) */
#define DK_LAY 2  /* stream, layout */
#define DK_MAX 28
_Static_assert(sizeof(C3D_Tex) == 24, "C3D_Tex is 6 words");
_Static_assert(offsetof(PlatGpuState, tex) == 26 * 4, "TEV key region");
_Static_assert(offsetof(PlatGpuState, cull) - offsetof(PlatGpuState, alpha_test_enable) == 16, "pixel key region");
_Static_assert(sizeof(PlatGpuState) - offsetof(PlatGpuState, scissor_x0) == 32, "scissor key region");

/* A table of kept words: 4-way sets, entry = [hash, words (0: empty), stamp, key..., words...] */
#define DT_WAYS 4
typedef struct {
    u32 slots, keyw, capw, stride, stamp;
    u32* mem;
} DTab;
static DTab s_dtab[DC_N];
static const char* const k_dc_name[DC_N] = {"tev", "tex", "pix", "lay"};
static u32 s_dkey[3][DK_MAX]; /* the keys of the class blocks the GPU holds */
static int s_gpu_valid;        /* bit c: s_dkey[c] is what the GPU holds */
static int s_lay_valid;        /* the GPU holds the attribute setup of v_stream / v_layout */
static int s_shadow_stale;     /* kept words went to the GPU since citro3d's setters last saw the state in force */
static int s_state_pending;    /* a CMD_STATE or delta not sent yet (gxdirect sends the state at the next draw) */
static u32 s_cap[512];         /* capture scratch */
static u32 s_cap2[512];        /* gxdirect=2: the second build */
static u32 s_tpl[32], s_tpl_n, s_tpl_idx, s_tpl_cnt; /* the draw packet */
static struct {
    u32 draws, copied[DC_N], captured[DC_N], uncached, flushes, runs, degenerate;
    u32 checks, mismatches;
    u32 maxw[DC_N];
    u32 fl_calls, fl_bytes, fl_ranges; /* GSPGPU_FlushDataCache calls, bytes, and stream ranges among them (render thread) */
} s_dst;
static u32 s_dlog_every, s_dlog_n;

static u32 dkey_hash(const u32* k, u32 n) {
    u32 h = 2166136261u;
    for (u32 i = 0; i < n; i++) {
        h = (h ^ k[i]) * 16777619u;
    }
    /* FNV's low bits depend only on the inputs' low bits (aligned pointers, sizes in the upper half): mix the high
     * bits down before the set index takes the low ones */
    h ^= h >> 16;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    h *= 0xC2B2AE35u;
    h ^= h >> 16;
    return h;
}

static u32* dtab_find(DTab* t, const u32* key, u32 h) {
    u32 i = h & (t->slots - 1) & ~(DT_WAYS - 1u);
    for (u32 k = 0; k < DT_WAYS; k++) {
        u32* e = t->mem + (size_t)(i + k) * t->stride;
        if (e[1] != 0 && e[0] == h && memcmp(e + 3, key, t->keyw * 4) == 0) {
            e[2] = ++t->stamp;
            return e;
        }
    }
    return NULL;
}

static void dtab_put(DTab* t, u32* e, const u32* key, u32 h, const u32* w, u32 n) {
    if (n == 0 || n > t->capw) {
        s_dst.uncached++;
        return;
    }
    if (e == NULL) { /* an empty way, else the least recently used */
        u32 i = h & (t->slots - 1) & ~(DT_WAYS - 1u);
        e = t->mem + (size_t)i * t->stride;
        for (u32 k = 1; k < DT_WAYS && e[1] != 0; k++) {
            u32* x = t->mem + (size_t)(i + k) * t->stride;
            if (x[1] == 0 || (s32)(x[2] - e[2]) < 0) {
                e = x;
            }
        }
    }
    e[0] = h;
    e[1] = n;
    e[2] = ++t->stamp;
    memcpy(e + 3, key, t->keyw * 4);
    memcpy(e + 3 + t->keyw, w, n * 4);
}

/* Words into citro3d's command buffer where GPUCMD_Add would put them. GPUCMD_Add keeps the offset even, and on a
 * full buffer it stops in svcBreak: so does this. */
/* gxonehop=2: the words the gxdirect replay writes itself in this record (G), compared with the one-hop words */
static u32* s_ohv_g;
static u32 s_ohv_gn, s_ohv_gcap;
static int s_ohv_on; /* 1 collecting, 2 overflowed (no compare), 0 off */
static void ohv_g(const u32* w, u32 n) {
    if (s_ohv_on != 1) {
        return;
    }
    if (s_ohv_gn + n > s_ohv_gcap) {
        s_ohv_on = 2;
        return;
    }
    memcpy(s_ohv_g + s_ohv_gn, w, n * 4);
    s_ohv_gn += n;
}
#define OHV_FROM(off0) ohv_g(gpuCmdBuf + (off0), gpuCmdBufOffset - (off0))

static void cmd_put(const u32* w, u32 n) {
    ohv_g(w, n);
    if ((gpuCmdBufOffset & 1) || gpuCmdBufOffset + n > gpuCmdBufSize) {
        PLOG_E("gxdirect: command buffer offset %lu of %lu words, %lu more: no room", (unsigned long)gpuCmdBufOffset,
               (unsigned long)gpuCmdBufSize, (unsigned long)n);
        svcBreak(USERBREAK_PANIC);
    }
    memcpy(gpuCmdBuf + gpuCmdBufOffset, w, n * 4);
    gpuCmdBufOffset += n;
}

/* citro3d's pending work goes out now, before kept words it would otherwise overwrite later. */
static void c3d_flush(void) {
    u32 f = C3DX_FLAGS;
    if (!s_c3d_unif && (f & ~(C3DXF_ACTIVE | C3DXF_DRAWUSED)) == 0) {
        return;
    }
    if (f & C3DXF_CLASS) {
        s_gpu_valid = 0;
    }
    if (f & C3DXF_ATTRBUF) {
        s_lay_valid = 0;
    }
    C3Di_UpdateContext();
    s_c3d_unif = 0;
    s_dst.flushes++;
    s_cen.fl[s_cen_site]++;
}

/* The words C3Di_UpdateContext emits for what the setters since the last flush dirtied. A fog LUT bound while fog
 * is off stays pending in citro3d; it is kept out of the capture (with gxdirect, fog_bind sends LUTs itself). */
static u32 c3d_capture(u32* out, u32 cap) {
    u32 *buf, size, off;
    u32 keep = C3DX_FLAGS & C3DXF_FOGLUT;
    C3DX_FLAGS &= ~C3DXF_FOGLUT;
    GPUCMD_GetBuffer(&buf, &size, &off);
    GPUCMD_SetBuffer(out, cap, 0);
    C3Di_UpdateContext();
    u32 n = gpuCmdBufOffset;
    GPUCMD_SetBuffer(buf, size, off);
    C3DX_FLAGS |= keep;
    return n;
}

/* One block: the kept words when the key is known, else citro3d's setters (`apply`) and a capture.
 * gxdirect=2 captures every time and compares with the kept words. */
static void direct_block(int c, const u32* key, void (*apply)(const void*), const void* arg) {
    DTab* t = &s_dtab[c];
    u32 h = dkey_hash(key, t->keyw);
    u32* e = dtab_find(t, key, h);
    if (e != NULL && s_direct == 1) {
        cmd_put(e + 3 + t->keyw, e[1]);
        s_dst.copied[c]++;
        return;
    }
    RPHASE(8);
    s_cen_site = 0;
    c3d_flush(); /* nothing is pending here (the draw flushed first); kept for safety */
    apply(arg);
    u32 n = c3d_capture(s_cap, sizeof(s_cap) / 4);
    s_c3d_unif = 0; /* the capture took everything citro3d had pending */
    if (n > s_dst.maxw[c]) {
        s_dst.maxw[c] = n;
    }
    if (e != NULL) {
        s_dst.checks++;
        if (e[1] != n || memcmp(e + 3 + t->keyw, s_cap, n * 4) != 0) {
            if (s_dst.mismatches++ < 8) {
                PLOG_W("gxdirect verify: %s block differs from citro3d's words (kept %lu words, now %lu)", k_dc_name[c],
                       (unsigned long)e[1], (unsigned long)n);
            }
        }
    }
    dtab_put(t, e, key, h, s_cap, n);
    cmd_put(s_cap, n);
    s_dst.captured[c]++;
    RPHASE(3);
}

static void apply_tev_cb(const void* a) { apply_tev((const PlatGpuState*)a, 1); }
static void apply_tex_cb(const void* a) { tex_bind3((C3D_Tex* const*)a); }
static void apply_pix_cb(const void* a) { apply_pix((const PlatGpuState*)a, 1); }

/* The state's three classes, each sent when the GPU does not hold its key. Returns 1 when the pixel block went out
 * (it sets the cull mode to none). */
static int direct_state(const PlatGpuState* st) {
    u32 k[DK_MAX];
    int pix = 0;
    memcpy(k, st, 26 * 4);
    k[26] = st->fog_enable;
    k[27] = st->fog_enable ? st->fog_color : 0;
    if (!(s_gpu_valid & 1) || memcmp(k, s_dkey[DC_TEV], DK_TEV * 4) != 0) {
        direct_block(DC_TEV, k, apply_tev_cb, st);
        memcpy(s_dkey[DC_TEV], k, DK_TEV * 4);
    }
    /* textures: the sampler setters first, then the objects are the key */
    C3D_Tex* t[3];
    tex_prepare(st, t);
    for (int u = 0; u < 3; u++) {
        memcpy(k + 6 * u, t[u], sizeof(C3D_Tex));
    }
    if (!(s_gpu_valid & 2) || memcmp(k, s_dkey[DC_TEX], DK_TEX * 4) != 0) {
        direct_block(DC_TEX, k, apply_tex_cb, t);
        memcpy(s_dkey[DC_TEX], k, DK_TEX * 4);
    }
    memcpy(k, &st->alpha_test_enable, 16);
    memcpy(k + 4, &st->scissor_x0, 32);
    if (!(s_gpu_valid & 4) || memcmp(k, s_dkey[DC_PIX], DK_PIX * 4) != 0) {
        /* a viewport under one pixel is not set (apply_pix): the GPU keeps the last one, which the key does not name */
        float tx, ty, tw, th;
        efb_to_target_rect(st->viewport_x, st->viewport_y, st->viewport_w, st->viewport_h, &tx, &ty, &tw, &th);
        if (!(tw >= 1 && th >= 1)) {
            s_dst.degenerate++;
        }
        direct_block(DC_PIX, k, apply_pix_cb, st);
        memcpy(s_dkey[DC_PIX], k, DK_PIX * 4);
        pix = 1;
        /* kept words do not run apply_pix: the empty-scissor flag of this key (scissor guard, c883edf) */
        int sc[4];
        s_scissor_empty = scissor_rect(st, sc);
    }
    s_gpu_valid = 7;
    s_shadow_stale = 1;
    return pix;
}

static void vsh_apply_layout(const void* stream, u32 layout, C3D_AttrInfo* ai, C3D_BufInfo* vbi);
typedef struct {
    const void* stream;
    u32 layout;
    C3D_AttrInfo* ai;
    C3D_BufInfo* vbi;
} LayArg;
static void apply_lay_cb(const void* a) {
    const LayArg* l = (const LayArg*)a;
    vsh_apply_layout(l->stream, l->layout, l->ai, l->vbi);
}

static void direct_layout(const void* stream, u32 layout, C3D_AttrInfo* ai, C3D_BufInfo* vbi) {
    u32 k[DK_LAY] = {(u32)(uintptr_t)stream, layout};
    LayArg a = {stream, layout, ai, vbi};
    direct_block(DC_LAY, k, apply_lay_cb, &a);
    s_lay_valid = 1;
    s_shadow_stale = 1;
}

/* GPUREG_FACECULLING_CONFIG as C3Di_EffectBind writes it */
static void direct_cull(GPU_CULLMODE m) {
    u32 o = gpuCmdBufOffset;
    GPUCMD_AddWrite(GPUREG_FACECULLING_CONFIG, (u32)m & 3);
    OHV_FROM(o);
}

/* The pending uniform rows, as C3D_UpdateUniforms writes a run of dirty rows. citro3d's copy of the rows is kept
 * equal, so an upload of its own (after C3Di_DirtyUniforms) writes the same values. */
static void direct_unif_run(u32 i, u32 j) {
    GPUCMD_AddWrite(GPUREG_VSH_FLOATUNIFORM_CONFIG, 0x80000000u | i);
    GPUCMD_AddWrites(GPUREG_VSH_FLOATUNIFORM_DATA, &s_vval[i][0], (j - i) * 4);
}

static void direct_unif_flush(void) {
    if ((s_vpend[0] | s_vpend[1] | s_vpend[2]) == 0) {
        return;
    }
    u32 i = 0;
    while (i < 96) {
        u32 wd = s_vpend[i >> 5] >> (i & 31);
        if (wd == 0) {
            i = (i | 31) + 1;
            continue;
        }
        if (!(wd & 1)) {
            i += (u32)__builtin_ctz(wd);
            continue;
        }
        u32 j = i;
        while (j < 96 && (s_vpend[j >> 5] >> (j & 31) & 1)) {
            j++;
        }
        memcpy(&C3D_FVUnif[GPU_VERTEX_SHADER][i], s_vval[i], (j - i) * 16);
        if (s_direct == 2) {
            /* the same rows through citro3d (nothing else is dirty: the draw flushed citro3d first) */
            u32 *buf, size, off;
            GPUCMD_GetBuffer(&buf, &size, &off);
            GPUCMD_SetBuffer(s_cap, sizeof(s_cap) / 4, 0);
            direct_unif_run(i, j);
            u32 n1 = gpuCmdBufOffset;
            GPUCMD_SetBuffer(s_cap2, sizeof(s_cap2) / 4, 0);
            memset(&C3D_FVUnifDirty[GPU_VERTEX_SHADER][i], 1, j - i);
            C3D_UpdateUniforms(GPU_VERTEX_SHADER);
            u32 n2 = gpuCmdBufOffset;
            GPUCMD_SetBuffer(buf, size, off);
            s_dst.checks++;
            if (n1 != n2 || memcmp(s_cap, s_cap2, n1 * 4) != 0) {
                if (s_dst.mismatches++ < 8) {
                    PLOG_W("gxdirect verify: uniform rows %lu..%lu: %lu words, citro3d %lu", (unsigned long)i,
                           (unsigned long)j - 1, (unsigned long)n1, (unsigned long)n2);
                }
            }
        }
        u32 o = gpuCmdBufOffset;
        direct_unif_run(i, j);
        OHV_FROM(o);
        s_dst.runs++;
        i = j;
    }
    s_vpend[0] = s_vpend[1] = s_vpend[2] = 0;
}

/* C3D_DrawElements(GPU_TRIANGLES, count, C3D_UNSIGNED_SHORT, idx) after its C3Di_UpdateContext */
static void direct_draw(const u16* idx, u32 count) {
    u32 pa = osConvertVirtToPhys(idx);
    u32 base = C3DX_BUFBASE;
    if (pa < base) {
        return; /* as C3D_DrawElements */
    }
    s_dst.draws++;
    if (s_direct == 2) {
        u32 off0 = gpuCmdBufOffset;
        C3D_DrawElements(GPU_TRIANGLES, (int)count, C3D_UNSIGNED_SHORT, idx);
        memcpy(s_cap, s_tpl, s_tpl_n * 4);
        s_cap[s_tpl_idx] = (pa - base) | (u32)C3D_UNSIGNED_SHORT << 31;
        s_cap[s_tpl_cnt] = count;
        s_dst.checks++;
        if (gpuCmdBufOffset - off0 != s_tpl_n || memcmp(gpuCmdBuf + off0, s_cap, s_tpl_n * 4) != 0) {
            if (s_dst.mismatches++ < 8) {
                PLOG_W("gxdirect verify: draw packet differs from C3D_DrawElements' (%lu words, citro3d %lu)",
                       (unsigned long)s_tpl_n, (unsigned long)(gpuCmdBufOffset - off0));
            }
        }
        return;
    }
    if ((gpuCmdBufOffset & 1) || gpuCmdBufOffset + s_tpl_n > gpuCmdBufSize) {
        C3D_DrawElements(GPU_TRIANGLES, (int)count, C3D_UNSIGNED_SHORT, idx); /* libctru reports the full buffer */
        return;
    }
    u32* p = gpuCmdBuf + gpuCmdBufOffset;
    memcpy(p, s_tpl, s_tpl_n * 4);
    p[s_tpl_idx] = (pa - base) | (u32)C3D_UNSIGNED_SHORT << 31;
    p[s_tpl_cnt] = count;
    ohv_g(p, s_tpl_n);
    gpuCmdBufOffset += s_tpl_n;
    C3DX_FLAGS |= C3DXF_DRAWUSED;
}

/* The fog LUT: citro3d writes it only once fog is on (C3Di_UpdateContext); with gxdirect it goes out at once with
 * the same words (index 0, then the 128 entries) and is taken off citro3d's pending list. */
static void fog_bind(const void* body) {
    static C3D_FogLut lut;
    /* citro3d takes 256 floats: the 128 table values, then each entry's difference to the next; the record holds
     * the 129 values of PlatGpuState.fog_lut */
    const float* v = (const float*)body;
    float data[256];
    for (int i = 0; i < 128; i++) {
        data[i] = v[i];
        data[128 + i] = v[i + 1] - v[i];
    }
    FogLut_FromArray(&lut, data);
    C3D_FogLutBind(&lut);
    if (s_direct) {
        u32 o = gpuCmdBufOffset;
        GPUCMD_AddWrite(GPUREG_FOG_LUT_INDEX, 0);
        GPUCMD_AddWrites(GPUREG_FOG_LUT_DATA0, lut.data, 128);
        OHV_FROM(o);
        C3DX_FLAGS &= ~C3DXF_FOGLUT;
    }
}

#define TPL_IDX_MARK 0xA5A5A5A4u
#define TPL_CNT_MARK 0x5A5A5A5Au
static u32 s_oh_base; /* the attribute buffers' base address (BufInfo_Init's base_paddr; gxonehop's draw packets) */
static int dtab_alloc(void);
static int direct_init(void) {
    /* citro3d's context words: the flags (active bit; C3D_SetBufInfo sets the buffer bit) and the buffer base
     * (C3D_SetBufInfo copies the BufInfo there) */
    u32 f0 = C3DX_FLAGS;
    C3D_BufInfo bi;
    BufInfo_Init(&bi);
    C3D_SetBufInfo(&bi);
    u32 f1 = C3DX_FLAGS;
    if (!(f0 & C3DXF_ACTIVE) || !(f1 & 0x8u) || bi.base_paddr == 0 || C3DX_BUFBASE != bi.base_paddr) {
        PLOG_W("gxdirect: citro3d's context is not laid out as expected (flags %08lx -> %08lx, base %08lx): off",
               (unsigned long)f0, (unsigned long)f1, (unsigned long)C3DX_BUFBASE);
        return 0;
    }
    s_oh_base = bi.base_paddr;
    /* C3D_DrawElements' packet for triangles (citro3d 1.7.1 drawElements.c; checked against libcitro3d.a) */
    u32 *buf, size, off;
    GPUCMD_GetBuffer(&buf, &size, &off);
    GPUCMD_SetBuffer(s_tpl, sizeof(s_tpl) / 4, 0);
    GPUCMD_AddMaskedWrite(GPUREG_PRIMITIVE_CONFIG, 2, GPU_GEOMETRY_PRIM);
    GPUCMD_AddWrite(GPUREG_RESTART_PRIMITIVE, 1);
    GPUCMD_AddWrite(GPUREG_INDEXBUFFER_CONFIG, TPL_IDX_MARK);
    GPUCMD_AddWrite(GPUREG_NUMVERTICES, TPL_CNT_MARK);
    GPUCMD_AddWrite(GPUREG_VERTEX_OFFSET, 0);
    GPUCMD_AddMaskedWrite(GPUREG_GEOSTAGE_CONFIG, 2, 0x100);
    GPUCMD_AddMaskedWrite(GPUREG_GEOSTAGE_CONFIG2, 2, 0x100);
    GPUCMD_AddMaskedWrite(GPUREG_START_DRAW_FUNC0, 1, 0);
    GPUCMD_AddWrite(GPUREG_DRAWELEMENTS, 1);
    GPUCMD_AddMaskedWrite(GPUREG_START_DRAW_FUNC0, 1, 1);
    GPUCMD_AddMaskedWrite(GPUREG_GEOSTAGE_CONFIG, 2, 0);
    GPUCMD_AddMaskedWrite(GPUREG_GEOSTAGE_CONFIG2, 2, 0);
    GPUCMD_AddWrite(GPUREG_VTX_FUNC, 1);
    GPUCMD_AddMaskedWrite(GPUREG_PRIMITIVE_CONFIG, 0x8, 0);
    GPUCMD_AddMaskedWrite(GPUREG_PRIMITIVE_CONFIG, 0x8, 0);
    s_tpl_n = gpuCmdBufOffset;
    GPUCMD_SetBuffer(buf, size, off);
    int fi = -1, fc = -1;
    for (u32 i = 0; i < s_tpl_n; i += 2) { /* one parameter per command: [parameter, header] pairs */
        if (s_tpl[i] == TPL_IDX_MARK) {
            fi = (int)i;
        }
        if (s_tpl[i] == TPL_CNT_MARK) {
            fc = (int)i;
        }
    }
    if (s_tpl_n != 30 || fi < 0 || fc < 0) {
        PLOG_W("gxdirect: unexpected draw packet (%lu words): off", (unsigned long)s_tpl_n);
        return 0;
    }
    s_tpl_idx = (u32)fi;
    s_tpl_cnt = (u32)fc;
    s_dlog_every = (u32)plat_switch_int("gxthreadstats", plat_switch_int("gxstats", 0));
    if (s_onehop == 1) {
        /* gxonehop=1 draws nothing through the replay's tables (the shader path's words come from s_otab): they are
         * allocated only if gxonehop turns out off (dtab_alloc) */
        PLOG_I("gxdirect=%d: draw packet %lu words, kept words 0 KB (gxonehop=1 uses its own tables)", s_direct,
               (unsigned long)s_tpl_n);
        return 1;
    }
    return dtab_alloc();
}

/* The replay's tables of kept words (gxdirect: direct_block; gxonehop=2: the compare). 1 on success. */
static int dtab_alloc(void) {
    if (s_dtab[0].mem != NULL) {
        return 1;
    }
    /* largest blocks (counted from the encoders): tev 42, tex 30, pix 46, lay 76 words; a larger one is not kept */
    static const u16 k_slots0[DC_N] = {256, 512, 256, 512}, k_slots2[DC_N] = {512, 2048, 512, 1024};
    const u16* k_slots = s_onehop == 2 ? k_slots2 : k_slots0; /* gxonehop=2 looks up the one-hop keys here */
    static const u16 k_keyw[DC_N] = {DK_TEV, DK_TEX, DK_PIX, DK_LAY};
    static const u16 k_capw[DC_N] = {44, 32, 48, 76};
    u32 bytes = 0;
    for (int c = 0; c < DC_N; c++) {
        DTab* t = &s_dtab[c];
        t->slots = k_slots[c];
        t->keyw = k_keyw[c];
        t->capw = k_capw[c];
        t->stride = 3 + t->keyw + t->capw;
        t->mem = calloc((size_t)t->slots * t->stride, 4);
        bytes += t->slots * t->stride * 4;
        if (t->mem == NULL) {
            PLOG_W("gxdirect: no memory for the kept words (%lu KB): off", (unsigned long)(bytes >> 10));
            for (int d = 0; d < c; d++) {
                free(s_dtab[d].mem);
                s_dtab[d].mem = NULL;
            }
            return 0;
        }
    }
    PLOG_I("gxdirect=%d: draw packet %lu words, kept words %lu KB", s_direct, (unsigned long)s_tpl_n,
           (unsigned long)(bytes >> 10));
    return 1;
}

static void direct_log(void) {
    if (!s_direct || s_dlog_every == 0 || ++s_dlog_n < s_dlog_every) {
        return;
    }
    u32 n = s_dlog_n;
    s_dlog_n = 0;
    /* two lines: the log holds about 250 characters per line. Both are left out while the gxdirect draw counters are all
     * zero (the gxone path draws everything), so a window has the data-cache line only. */
    int live = s_dst.draws != 0 || s_dst.checks != 0 || s_dst.mismatches != 0 || s_dst.uncached != 0 ||
               s_dst.degenerate != 0 || s_dst.runs != 0;
    if (live) PLOG_I("gxdirect frame %lu: per frame %lu draws, kept tev %lu tex %lu pix %lu lay %lu, captured %lu %lu %lu %lu, "
           "c3d flushes %lu, unif runs %lu",
           (unsigned long)s_frame_counter, (unsigned long)(s_dst.draws / n), (unsigned long)(s_dst.copied[0] / n),
           (unsigned long)(s_dst.copied[1] / n), (unsigned long)(s_dst.copied[2] / n),
           (unsigned long)(s_dst.copied[3] / n), (unsigned long)(s_dst.captured[0] / n),
           (unsigned long)(s_dst.captured[1] / n), (unsigned long)(s_dst.captured[2] / n),
           (unsigned long)(s_dst.captured[3] / n), (unsigned long)(s_dst.flushes / n), (unsigned long)(s_dst.runs / n));
    if (live) PLOG_I("gxdirect frame %lu, in %lu frames: verify checks %lu mismatches %lu, uncached %lu, degenerate viewport %lu, "
           "largest %lu %lu %lu %lu words",
           (unsigned long)s_frame_counter, (unsigned long)n, (unsigned long)s_dst.checks,
           (unsigned long)s_dst.mismatches, (unsigned long)s_dst.uncached, (unsigned long)s_dst.degenerate,
           (unsigned long)s_dst.maxw[0], (unsigned long)s_dst.maxw[1], (unsigned long)s_dst.maxw[2],
           (unsigned long)s_dst.maxw[3]);
    PLOG_I("gxdirect frame %lu: data-cache cleans per frame %lu calls (%lu stream ranges), %lu bytes (%s); "
           "heap stores %lu, %lu us each",
           (unsigned long)s_frame_counter, (unsigned long)(s_dst.fl_calls / n), (unsigned long)(s_dst.fl_ranges / n),
           (unsigned long)(s_dst.fl_bytes / n), s_gpustore ? "svc store" : "svc flush", (unsigned long)s_clean_n,
           (unsigned long)(s_clean_n ? s_clean_ticks / (SYSCLOCK_ARM11 / 1000000u) / s_clean_n : 0));
    if (plat_switch_int("c3dcensus", 0) > 0) { /* switch c3dcensus=1: the line (the counters are plain increments) */
        PLOG_I("c3dcensus frame %lu, per frame: records %lu drains %lu begins %lu ends %lu | clears %lu copies %lu (passes %lu "
               "splits %lu tcopies %lu) cpu draws %lu presents %lu warps %lu | repath %lu leaves %lu | flushes by site "
               "capture %lu ohcap %lu vshdraw %lu ohflush %lu stmark %lu",
               (unsigned long)s_frame_counter, (unsigned long)(s_cen.records / n), (unsigned long)(s_cen.drains / n),
               (unsigned long)(s_cen.begins / n), (unsigned long)(s_cen.ends / n), (unsigned long)(s_cen.clears / n),
               (unsigned long)(s_cen.copies / n), (unsigned long)(s_cen.copy_passes / n), (unsigned long)(s_cen.splits / n),
               (unsigned long)(s_cen.tcopies / n), (unsigned long)(s_cen.cpu_draws / n), (unsigned long)(s_cen.presents / n),
               (unsigned long)(s_cen.warps / n), (unsigned long)(s_cen.repath / n), (unsigned long)(s_cen.leaves / n),
               (unsigned long)(s_cen.fl[0] / n), (unsigned long)(s_cen.fl[1] / n), (unsigned long)(s_cen.fl[2] / n),
               (unsigned long)(s_cen.fl[3] / n), (unsigned long)(s_cen.fl[4] / n));
    }
    memset(&s_cen, 0, sizeof(s_cen));
    s_clean_ticks = 0;
    s_clean_n = 0;
    memset(&s_dst, 0, sizeof(s_dst));
}

/* ---- gxonehop (stage 5): the recording thread writes the shader path's PICA words ----
 *
 * With gxonehop=1 the thread that records (the game thread: gxonehop turns gxthread off) does what the gxdirect
 * replay does for shader-path draws, at the time of the call, into the record's word arena: the state's three class
 * blocks and the attribute setup copied from its own tables of kept words, the uniform rows, the cull word, the
 * draw packet, the fog LUT. Its model of what the GPU holds follows the replay's rules exactly (state sent at the
 * next draw, a block only when its key differs from the one held, a record starts with nothing held, a clear, copy or
 * CPU-path draw leaves nothing held). The record keeps only what the render thread must do itself:
 *  - CMD_OH_WORDS: a run of words, copied into citro3d's command buffer;
 *  - CMD_OH_FLUSH: before the first draw after citro3d work: the vsh switch on, citro3d's pending words out
 *    (the replay's c3d_flush);
 *  - CMD_OH_UNIF: the `lit` bool and the light count int uniform, which stay with citro3d;
 *  - CMD_OH_CAPTURE: a block whose key the tables do not hold yet: the render thread runs citro3d's setters and
 *    captures the words as gxdirect does, and the recording thread takes them into its tables when the record comes
 *    back (a later capture of the same key in the same record copies them: `ref`);
 *  - CMD_OH_MARK: the stereo boundary. After a scene draw or copy, before the next screen-layer draw, clear,
 *    CPU-path draw or the record's end. The model then holds nothing (the next draw sends its full state) and the
 *    mark carries the uniform rows, the fog LUT and the uniforms of citro3d in force, so the 2D tail after the last
 *    mark is self-contained: in stereo the render thread splits there, and replays the tail for the second eye
 *    with the mark's words first. In mono a mark does nothing.
 *  - CMD_STATE (whole) before a clear, copy or CPU-path draw when the state changed: citro3d's setters need it.
 * gxonehop=2 renders as gxdirect=1 from the full record and builds the words of mode 1 next to it (side list,
 * marks also in the record so the replay drops what it holds there as mode 1 does); after each mono record the
 * render thread compares them word for word with the words the replay wrote itself. */
#define OH_SIDE_BYTES (192u << 10)
#define OH_ROOM_BYTES 3072u /* record bytes a shader draw's commands, a CMD_STATE and a mark need at most */
#define OH_DRAW_WORDS 1024u /* arena words of one shader draw at most (3 blocks, a layout, all rows, the packet) */
#define OH_MARK_WORDS s_oh_markw /* arena words of a mark at most (all rows, the fog LUT; gxstereo=3: and the tail start's blocks) */
#define OH_PENDING 0xFFFFFFFFu
#define OH_CAPW 76u

typedef struct {
    const u32* w;
    u32 n, draws;
    u32 tail; /* gxchunk: the list end after the n words (pica_enc_list_end): the run is a GPU command list */
    u32 c0, nc; /* gxcall: the run's chunk calls, r->calls[c0 .. c0 + nc) */
} OhWords;
/* gxcall: one chunk call in a record's ow (pica_enc_call's words at ow[at .. at + len), the SIZE0 value at ow[sz0]) */
typedef struct CkCall {
    u32 at, len, sz0;
    const u32* cw; /* the chunk: cn words a copy writes, then its return (PICA_RET_WORDS) */
    u32 cn;
    u32 half, hep; /* the store half and its epoch at the call (gxcall=2: a half started again is not compared) */
} CkCall;
#define CK_CALLS 2048u /* calls per record (more: copied) */
typedef struct {
    s32 lit, lcount; /* -1: unchanged */
} OhUnif;
typedef struct OhCap {
    u32 cls, n; /* n: the captured words, filled by the render thread (0: not kept) */
    const struct OhCap* ref;
    u32 key[DK_MAX];
    u32 res[OH_CAPW];
    u32 dbg[3]; /* texture handles (verify log) */
    u32 encn;   /* gxone=2: the encoder's words for this key, compared with res when the record comes back */
    u32 enc[48];
} OhCap;
typedef struct {
    s32 lit, lcount;
    const u32* w;
    u32 n;
    /* gxstereo=3: the tail start, at the last mark only: the first n1 words, then citro3d's flush when `flush`, then the
     * rest, then the layout block of `lay` (a capture of this record, its words known when the replay gets here).
     * A mark of the other kinds has n1 == n, no flush, no lay. */
    u32 n1, flush;
    const OhCap* lay;
} OhMark;

/* the recording thread's model of the GPU (mirrors the replay's s_dkey, s_gpu_valid, v_* ...) */
static struct {
    u32 dkey[3][DK_MAX];
    int gpu_valid, lay_valid, vsh_mode, c3d, scissor_empty;
    const void* v_stream;
    u32 v_layout, v_scales, v_cull;
    s32 lit, lcount; /* the values the last CMD_OH_UNIF set (-1: none in this record) */
    u32 fog[128];
    int fog_valid;
    u32 chunk0, chunk_draws; /* the open run of words starts at chunk0 */
    u32 call0;               /* gxcall: the open run's first call in r->calls */
    u32* packet;             /* the last draw packet, while a draw may merge into it */
    PlatGpuState given;      /* the last CMD_STATE (gxonehop=1) */
    int given_valid;
    int after_scene, scene_seen;
    int st_off; /* gxstereo=1: this record writes no stereo mark */
    u32 gdraw, seq;
    u32 held[3], held_ep; /* gxone: the class block ids the GPU holds (valid with gpu_valid), the texture epoch */
    s32 ent_want, ent_gpu; /* the entry the last uniform block needs, the entry the record's words set (-1: none) */
} s_om;
/* gxstereo=3/4: what the model held at the last mark (the tail start is built from it at the record's end) */
static struct {
    int valid;
    s32 lit, lcount;
    u32 gpu_valid, held[3], held_ep, v_cull, v_layout;
    int lay_valid, fog_valid;
    const void* v_stream;
    u32 rows_valid[3];
    u32 rows[96][4];
    u32 fog[128];
} s_tm;
static VshDraw s_oh_md; /* gxonehop=1: the last shader draw, while one may merge into it (s_last_vdraw) */
static DTab s_otab[DC_N];
static u32 s_oh_words; /* arena words per record */
static struct {
    u32 draws, merged, skipped, copied[DC_N], caps, refs, flushes, ops, marks, chunks, words, states;
    u32 vchg, entw; /* uniform blocks whose texture-unit pattern differs from the previous block's; entry writes */
} s_ost;
static struct {
    u32 chunks, words, caps, refs, marks;
    u32 checks, mismatches, unresolved, cmp_words, logged;
} s_orst;

static inline Record* oh_rec(void) { return &s_rec[s_cur]; }

/* switch gxown (port3ds/game/gx/gx_own.c): the frame list words the recording thread has written into its
 * record so far (it starts again at 0 with the next record). Cold: called only while gxown is on. */
__attribute__((noinline)) u32 plat_gpu_fl_words(void) { return oh_rec()->now; }

/* GPUCMD_Add's encoding (libctru 2.x: runs of 256 parameters at most, padded to an even length; checked against
 * GPUCMD_Add at start-up), into a buffer of our own: the recording thread cannot use libctru's global one. */
static u32* enc_add(u32* w, u32 header, const u32* p, u32 len) {
    if (len == 0) {
        len = 1;
    }
    while (len > 0) {
        u32 n = len < 256 ? len : 256;
        w[0] = p ? p[0] : 0;
        w[1] = header | (n - 1) << 20;
        if (n > 1) {
            if (p) {
                memcpy(w + 2, p + 1, (n - 1) * 4);
            } else {
                memset(w + 2, 0, (n - 1) * 4);
            }
        }
        w += n + 1;
        if (!(n & 1)) {
            *w++ = 0;
        }
        if ((s32)header < 0) {
            header += n;
        }
        len -= n;
        if (p) {
            p += n;
        }
    }
    return w;
}
static inline u32* enc_write(u32* w, u32 reg, u32 v) {
    w[0] = v;
    w[1] = GPUCMD_HEADER(0, 0xF, reg);
    return w + 2;
}

static void* side_put(u16 type, u32 size) {
    Record* r = oh_rec();
    u32 need = (u32)sizeof(CmdHead) + ((size + 3u) & ~3u);
    if (r->side_used + need > OH_SIDE_BYTES) {
        r->side_used = OH_SIDE_BYTES + 1; /* overflowed: this record is not compared */
        return NULL;
    }
    CmdHead* h = (CmdHead*)(r->side + r->side_used);
    h->type = type;
    h->size = (u16)(need - sizeof(CmdHead));
    r->side_used += need;
    return h + 1;
}

static void* oh_put(u16 type, u32 size) {
    if (s_onehop == 1) {
        return rec_put(type, size); /* closes the open run first */
    }
    oh_close();
    return side_put(type, size);
}

static void oh_close(void) {
    Record* r = oh_rec();
    if (r->now > s_om.chunk0) {
        OhWords* c = s_onehop == 1 ? rec_put(CMD_OH_WORDS, sizeof(OhWords)) : side_put(CMD_OH_WORDS, sizeof(OhWords));
        r = oh_rec();
        if (c != NULL) {
            u32 n = r->now - s_om.chunk0, tail = 0;
            if (s_chunk) {
                /* the run becomes a command list of its own: citro3d's split end after it (the words stay as they
                 * are; the render thread copies only the n words when it cannot submit the list) */
                tail = pica_enc_list_end(r->ow + r->now, n, s_om.chunk_draws != 0);
                r->now += tail;
                /* gxcall: each call's continuation runs to the end of this list */
                for (u32 i = s_om.call0; i < r->ncall; i++) {
                    const CkCall* k = &r->calls[i];
                    pica_enc_call_patch(r->ow + k->sz0, (r->now - (k->at + k->len)) * 4u);
                }
            }
            *c = (OhWords){r->ow + s_om.chunk0, n, s_om.chunk_draws, tail, s_om.call0, r->ncall - s_om.call0};
            s_ost.chunks++;
        } else {
            r->ncall = s_om.call0; /* the run is dropped */
        }
    }
    s_om.call0 = r->ncall;
    if (s_chunk) {
        r->now = (r->now + 3u) & ~3u; /* a list starts on a 16-byte boundary (the gap is never executed) */
    }
    s_om.chunk0 = r->now;
    s_om.chunk_draws = 0;
    s_om.packet = NULL;
}

static void oh_event(void) {
    s_last_draw = NULL;
    if (s_onehop == 1) {
        s_last_vdraw = NULL;
    }
    s_om.packet = NULL;
}

/* Room for one more shader draw (or what goes before a clear, copy or CPU-path draw) in this record: a segment
 * now, never in the middle of a draw's words. */
static void oh_need_room(u32 bytes, u32 words) {
    Record* r = oh_rec();
    if (r->used + bytes + OH_ROOM_BYTES + 64 > RECORD_BYTES ||
        r->now + r->xcall + words + OH_DRAW_WORDS + OH_MARK_WORDS > s_oh_words ||
        (s_onehop == 2 && r->side_used + OH_ROOM_BYTES > OH_SIDE_BYTES)) {
        flush_segment();
    } else if (s_onelist == 2 && !s_ol_cut && s_ol_total != 0 && r->now >= s_ol_total >> 1) {
        s_ol_cut = 1; /* gxonelist=2: the first half of the frame's words goes to the GPU now (at a draw's start) */
        flush_segment();
    } else if (s_kick && !s_ol_cut) {
        kick_check(r); /* gpukick: the words so far may go to the GPU now (at a draw's start) */
    }
}

static void oh_record_start(void) {
    Record* r = oh_rec();
    r->now = 0;
    r->side_used = 0;
    r->oh_split = -1;
    r->oh_tail_draws = r->oh_tail_z = 0;
    r->ncaps = 0;
    r->nckr = r->nckref = r->nckend = 0;
    r->ckover = 0;
    r->ncall = r->xcall = 0;
    memset(&s_om, 0, sizeof(s_om));
    s_om.v_scales = 0xFFFFFFFFu;
    s_om.c3d = 1;
    s_om.lit = -1;
    s_om.lcount = -1;
    s_om.ent_want = s_om.ent_gpu = -1;
    s_om.seq = s_submit_seq + 1;
    r->oh_st = !s_gxstereo || (r->st_on && stereo_maybe());
    s_om.st_off = !r->st_on || (s_gxstereo != 0 && s_gxstereo != 2 && !r->oh_st); /* master off: no mark at all */
    s_tm.valid = 0;
    r->tv_w = NULL;
    r->tv_off = -1;
    s_gst.mono_recs += !r->oh_st;
    vunif_reset_u(&s_vg);
    s_vg.pend[0] = s_vg.pend[1] = s_vg.pend[2] = 0;
    s_oh_state_pending = 0;
}

/* the stereo split's classes (stereo_split) */
enum { OHS_NONE, OHS_SCENE, OHS_LAYER };
static int oh_class(const PlatGpuState* st) {
    if (st->color_write == 0 && !st->depth_write) {
        return OHS_NONE;
    }
    return st->depth_far > STEREO_LAYER_FAR ? OHS_SCENE : OHS_LAYER;
}

/* runs of the rows in mask (3 words), as direct_unif_run writes them */
static u32* oh_rows_v(u32* w, const u32* mask, const u32 (*val)[4]);
static inline u32* oh_rows(u32* w, const u32* mask) { return oh_rows_v(w, mask, s_vg.val); }
static u32* oh_rows_v(u32* w, const u32* mask, const u32 (*val)[4]) {
    u32 i = 0;
    while (i < 96) {
        u32 wd = mask[i >> 5] >> (i & 31);
        if (wd == 0) {
            i = (i | 31) + 1;
            continue;
        }
        if (!(wd & 1)) {
            i += (u32)__builtin_ctz(wd);
            continue;
        }
        u32 j = i;
        while (j < 96 && (mask[j >> 5] >> (j & 31) & 1)) {
            j++;
        }
        w = enc_write(w, GPUREG_VSH_FLOATUNIFORM_CONFIG, 0x80000000u | i);
        w = enc_add(w, GPUCMD_HEADER(0, 0xF, GPUREG_VSH_FLOATUNIFORM_DATA), &val[i][0], (j - i) * 4);
        i = j;
    }
    return w;
}

static u32* oh_rows_u(u32* w, const u32* mask, const VUnif* u) { return oh_rows_v(w, mask, u->val); }

static u32 oh_tail_build(u32* w0, u32 room, u32* n1, const OhCap** lay);
static void oh_tail_finish(Record* r);

/* gxstereo=3/4: the model's state at a mark, kept for the tail start (oh_tail_build) */
static void oh_tail_snap(void) {
    s_tm.lit = s_om.lit;
    s_tm.lcount = s_om.lcount;
    s_tm.gpu_valid = (u32)s_om.gpu_valid;
    memcpy(s_tm.held, s_om.held, sizeof(s_tm.held));
    s_tm.held_ep = s_om.held_ep;
    s_tm.v_cull = s_om.v_cull;
    s_tm.v_layout = s_om.v_layout;
    s_tm.v_stream = s_om.v_stream;
    s_tm.lay_valid = s_om.lay_valid;
    s_tm.fog_valid = s_om.fog_valid;
    memcpy(s_tm.rows_valid, s_vg.valid, sizeof(s_tm.rows_valid));
    memcpy(s_tm.rows, s_vg.val, sizeof(s_tm.rows));
    if (s_om.fog_valid) {
        memcpy(s_tm.fog, s_om.fog, sizeof(s_tm.fog));
    }
}

/* gxstereo=3: a mark can stay empty when the model's blocks all have ids (or it holds none), as the tail start can then
 * be built from the ids at the record's end */
static int oh_tail_defer_ok(void) {
    if (s_om.gpu_valid == 0) {
        return 1;
    }
    return s_om.gpu_valid == 7 && s_om.held[0] != 0 && s_om.held[1] != 0 && s_om.held[2] != 0;
}

static void oh_mark(void) {
    if (s_om.st_off) {
        s_gst.skipped++; /* gxstereo=1, a mono record: the mark would do nothing at the replay */
        s_om.after_scene = 0;
        return;
    }
    if (s_gxstereo == 2 && !oh_rec()->oh_st) {
        s_gst.skipped++;
    }
    s_gst.marks++;
    oh_close();
    Record* r = oh_rec();
    int defer = s_gxstereo == 3 && oh_tail_defer_ok(); /* the mark writes nothing: the model goes on as if there were none */
    int snap = s_gxstereo == 4 || defer;
    s_gst.nodefer += s_gxstereo == 3 && !defer;
    if (snap) {
        oh_tail_snap();
    }
    u32* w0 = r->ow + r->now;
    u32* w = w0;
    if (!defer) {
        w = oh_rows(w0, s_vg.valid);
        if (s_om.ent_gpu >= 0) {
            w = enc_write(w, GPUREG_VSH_ENTRYPOINT, 0x7FFF0000u | s_ent_off[s_om.ent_gpu]); /* the tail starts with the entry */
        }
        if (s_om.fog_valid) {
            w = enc_write(w, GPUREG_FOG_LUT_INDEX, 0);
            w = enc_add(w, GPUCMD_HEADER(0, 0xF, GPUREG_FOG_LUT_DATA0), s_om.fog, 128);
        }
        r->now = (u32)(w - r->ow);
        if (s_chunk) {
            r->now = (r->now + 3u) & ~3u; /* the next list starts on a 16-byte boundary */
        }
    }
    s_om.chunk0 = r->now; /* the mark's words are not part of the run */
    OhMark* m = oh_put(CMD_OH_MARK, sizeof(OhMark));
    r = oh_rec();
    s_tm.valid = snap && m != NULL;
    if (m != NULL) {
        *m = (OhMark){s_om.lit, s_om.lcount, w0, (u32)(w - w0), (u32)(w - w0), 0, NULL};
        if (s_onehop == 1) {
            r->oh_split = (s32)((u8*)m - sizeof(CmdHead) - r->data);
        }
    }
    if (s_onehop == 2) {
        rec_put(CMD_OH_MARK, 0); /* the replay drops what it holds there too */
    }
    s_gst.tail_marks += defer;
    if (!defer) {
        s_om.gpu_valid = 0;
        s_om.lay_valid = 0;
        s_om.c3d = 1;
    }
    s_om.after_scene = 0;
    r->oh_tail_draws = r->oh_tail_z = 0;
    s_ost.marks++;
    oh_event();
}

static void oh_stereo_after(int cls, int zwrite) {
    if (s_om.st_off) {
        return; /* no marks in this record: no scene or layer bookkeeping for them */
    }
    Record* r = oh_rec();
    if (cls == OHS_SCENE) {
        s_om.after_scene = 1;
        s_om.scene_seen = 1;
        r->oh_tail_draws = r->oh_tail_z = 0;
    } else if (cls == OHS_LAYER) {
        r->oh_tail_draws++;
        r->oh_tail_z += zwrite != 0;
    }
}

static void oh_record_end(int present) {
    if (present && s_om.after_scene) {
        oh_mark();
    }
    oh_close();
    if (s_gxstereo >= 3 && present && s_tm.valid && oh_rec()->oh_split >= 0) {
        oh_tail_finish(oh_rec());
    }
    if (!s_om.scene_seen) {
        oh_rec()->oh_split = -1; /* no scene draw: the frame stays mono */
    }
}

static void oh_c3d_cmd(int what) {
    if (what == OHC_DRAW0 || what == OHC_DRAW) {
        if (s_om.after_scene && s_last_state_valid && oh_class(&s_last_state) != OHS_SCENE) {
            oh_mark();
        }
    } else if (what == OHC_CLEAR && s_om.after_scene) {
        oh_mark();
    }
    if (s_onehop == 1 && what != OHC_DRAW0 && s_last_state_valid &&
        (!s_om.given_valid || memcmp(&s_om.given, &s_last_state, sizeof(PlatGpuState)) != 0)) {
        PlatGpuState* d = rec_put(CMD_STATE, sizeof(PlatGpuState));
        if (d != NULL) {
            *d = s_last_state;
            s_om.given = s_last_state;
            s_om.given_valid = 1;
            s_ost.states++;
        }
    }
}

static void oh_after_c3d(int what) {
    if (what == OHC_DRAW0 || what == OHC_DRAW) {
        if (s_last_state_valid) {
            oh_stereo_after(oh_class(&s_last_state), s_last_state.depth_write);
        }
    } else if (what == OHC_COPY) {
        s_om.after_scene = 1;
        oh_rec()->oh_tail_draws = oh_rec()->oh_tail_z = 0;
    }
    if (what != OHC_DRAW0) {
        /* the replay's C3D_PATH and LEAVE_VSH: nothing is held, the vsh switch is off, citro3d has work pending */
        s_om.gpu_valid = 0;
        s_om.lay_valid = 0;
        s_om.vsh_mode = 0;
        s_om.c3d = 1;
    }
    oh_event();
}

/* scissor_rect without its log variables (any thread); `out` (x0 y0 x1 y1) may be NULL */
static int scissor_rect_n(const PlatGpuState* st, int* out) {
    float sx, sy, sw, sh;
    efb_to_target_rect(st->scissor_x0, st->scissor_y0, (float)(st->scissor_x1 - st->scissor_x0),
                       (float)(st->scissor_y1 - st->scissor_y0), &sx, &sy, &sw, &sh);
    float cx0 = sx < 0 ? 0 : sx > REGION_W ? REGION_W : sx;
    float cy0 = sy < s_clip_y0 ? s_clip_y0 : sy > s_clip_y1 ? s_clip_y1 : sy;
    float cx1 = sx + sw < 0 ? 0 : sx + sw > REGION_W ? REGION_W : sx + sw;
    float cy1 = sy + sh < s_clip_y0 ? s_clip_y0 : sy + sh > s_clip_y1 ? s_clip_y1 : sy + sh;
    int x0 = (int)cx0, y0 = (int)cy0, x1 = (int)cx1, y1 = (int)cy1;
    x1 += (float)x1 < cx1;
    y1 += (float)y1 < cy1;
    if (out != NULL) {
        out[0] = x0;
        out[1] = y0;
        out[2] = x1;
        out[3] = y1;
    }
    return x1 <= x0 || y1 <= y0;
}

static int oh_cpu_draw_keep(void) {
    if (scissor_rect_n(&s_last_state, NULL)) {
        return 1; /* skipped by the replay before the filter */
    }
    return plat_gpudump_draw_filter(s_frame_counter, s_om.seq, s_om.gdraw++);
}

static void oh_fog(const float* lut129) {
    oh_event();
    Record* r = oh_rec();
    if (r->now + 132 + OH_DRAW_WORDS + OH_MARK_WORDS > s_oh_words) {
        flush_segment();
        r = oh_rec();
    }
    C3D_FogLut lut;
    float data[256];
    for (int i = 0; i < 128; i++) {
        data[i] = lut129[i];
        data[128 + i] = lut129[i + 1] - lut129[i];
    }
    FogLut_FromArray(&lut, data);
    u32* w = enc_write(r->ow + r->now, GPUREG_FOG_LUT_INDEX, 0);
    w = enc_add(w, GPUCMD_HEADER(0, 0xF, GPUREG_FOG_LUT_DATA0), lut.data, 128);
    r->now = (u32)(w - r->ow);
    memcpy(s_om.fog, lut.data, sizeof(s_om.fog));
    s_om.fog_valid = 1;
}

static void oh_op(s32 lit, s32 lcount) {
    OhUnif* o = oh_put(CMD_OH_UNIF, sizeof(OhUnif));
    if (o != NULL) {
        o->lit = lit;
        o->lcount = lcount;
    }
    s_om.c3d = 1;
    s_ost.ops++;
}

static int s_oc_rot = -1; /* s_rot when oh_const last made rows (plat_gpu_vsh_const_d) */
static void oh_const_lit(const PlatGpuVshConst* c) {
    if (s_uloc_lit >= 0) {
        if (s_vshent) {
            static s32 s_prev_ent = -1;
            s32 e = vsh_ent_of(c);
            s_ost.vchg += e != s_prev_ent;
            s_prev_ent = e;
            s_om.ent_want = e;
        }
        s32 lit = vsh_bool_bits(c); /* bit 0 lit, bits 1-3 the texture units that work */
        if (lit != s_om.lit) {
            oh_op(lit, -1);
            s_om.lit = lit;
        }
    }
}

static void oh_const(const PlatGpuVshConst* c) {
    oh_event();
    vsh_const_rows(&s_vg, c);
    s_oc_rot = s_rot;
    oh_const_lit(c);
}

static struct {
    u32 checks, bad;
} s_vcd;
static VUnif s_vcd_snap, s_vcd_a;

static int s_fast; /* switch nmapfast (the game's): shortcuts that leave the words written as they were */
void plat_gpu_set_fast(int on) { s_fast = on; }

uint32_t plat_gpu_vsh_const_id(void) { return s_last_vconst_valid ? s_last_vconst_id : 0; }
void plat_gpu_vsh_const_verify(uint32_t* checks, uint32_t* bad) {
    *checks = s_vcd.checks;
    *bad = s_vcd.bad;
}

void plat_gpu_vsh_const_d(const PlatGpuVshConst* c, uint32_t id, uint32_t from, uint32_t changed, int verify) {
    if (s_onehop != 1 || !s_last_vconst_valid || from == 0 || from != s_last_vconst_id || id == 0 || s_oc_rot != s_rot) {
        plat_gpu_vsh_const(c, id);
        return;
    }
    if (id == s_last_vconst_id) {
        return; /* the same block: plat_gpu_vsh_const would scan it and return */
    }
    if (s_finite_on) {
        enum { TEXW = sizeof(c->tex) / 4, TGW = sizeof(c->tgsrc) / 4, CW = (sizeof(c->clrmix) + sizeof(c->matclr)) / 4,
               PW = (sizeof(c->post) + sizeof(c->postf)) / 4 };
        if (((changed & PLAT_VSH_R_CLIP) && vsh_words_bad((const u32*)c->clip, 16, 0xBFu)) ||
            ((changed & PLAT_VSH_R_TEX) && vsh_words_bad((const u32*)c->tex, TEXW, 0xFFu)) ||
            ((changed & PLAT_VSH_R_TGSRC) && vsh_words_bad((const u32*)c->tgsrc, TGW, 0xFFu)) ||
            ((changed & PLAT_VSH_R_CLR) && vsh_words_bad((const u32*)c->clrmix, CW, 0xFFu)) ||
            ((changed & PLAT_VSH_R_POST) && vsh_words_bad((const u32*)c->post, PW, 0xFFu))) {
            plat_gpu_vsh_const(c, id); /* a bad block: the full path makes it safe */
            return;
        }
    }
    s_last_vconst = *c;
    s_last_vconst_id = id;
    s_stats_frame.vsh_consts++;
    oh_event();
    if (verify) {
        s_vcd_snap = s_vg;
        vsh_const_rows_m(&s_vg, c, changed);
        s_vcd_a = s_vg;
        s_vg = s_vcd_snap;
        vsh_const_rows_m(&s_vg, c, PLAT_VSH_R_ALL);
        s_vcd.checks++;
        if (memcmp(&s_vcd_a, &s_vg, sizeof(VUnif)) != 0 && s_vcd.bad++ < 8) {
            PLOG_E("nmapfast verify: uniform rows differ (changed parts 0x%lx, block %lu from %lu)", (unsigned long)changed,
                   (unsigned long)id, (unsigned long)from);
        }
    } else {
        vsh_const_rows_m(&s_vg, c, changed);
    }
    s_oc_rot = s_rot;
    oh_const_lit(c);
}


static void oh_light(const PlatGpuVshLight* l) {
    oh_event();
    if (s_uloc_lit < 0) {
        return;
    }
    s32 x = vsh_light_rows(&s_vg, l);
    if (x != s_om.lcount) {
        oh_op(-1, x);
        s_om.lcount = x;
    }
}

/* A pending entry: the capture body that will hold the words, and the record (seq) it is in. */
static void oh_pend_put(DTab* t, u32* e, const u32* key, u32 h, const OhCap* b) {
    if (e == NULL) {
        u32 i = h & (t->slots - 1) & ~(DT_WAYS - 1u);
        e = t->mem + (size_t)i * t->stride;
        for (u32 k = 1; k < DT_WAYS && e[1] != 0; k++) {
            u32* x = t->mem + (size_t)(i + k) * t->stride;
            if (x[1] == 0 || (s32)(x[2] - e[2]) < 0) {
                e = x;
            }
        }
    }
    e[0] = h;
    e[1] = OH_PENDING;
    e[2] = ++t->stamp;
    memcpy(e + 3, key, t->keyw * 4);
    e[3 + t->keyw] = (u32)(uintptr_t)b;
    e[4 + t->keyw] = s_om.seq;
}

static const PlatGpuState* s_oh_dbg_st;
static OhCap* s_oh_lastcap; /* the capture the last oh_block made (NULL: none; gxone=2 hands it the encoder's words) */
static void oh_block(int c, const u32* key) {
    s_oh_lastcap = NULL;
    DTab* t = &s_otab[c];
    u32 h = dkey_hash(key, t->keyw);
    u32* e = dtab_find(t, key, h);
    Record* r = oh_rec();
    if (e != NULL && e[1] != OH_PENDING) {
        memcpy(r->ow + r->now, e + 3 + t->keyw, e[1] * 4);
        r->now += e[1];
        s_ost.copied[c]++;
        return;
    }
    OhCap* b = oh_put(CMD_OH_CAPTURE, sizeof(OhCap));
    if (b == NULL) {
        return;
    }
    r = oh_rec();
    b->cls = (u32)c;
    b->n = 0;
    b->ref = NULL;
    b->encn = 0;
    memcpy(b->key, key, t->keyw * 4);
    if (c == DC_TEX && s_oh_dbg_st != NULL) {
        for (int u = 0; u < 3; u++) {
            b->dbg[u] = s_oh_dbg_st->tex[u].handle;
        }
    }
    if (e != NULL && e[4 + t->keyw] == s_om.seq) {
        b->ref = (const OhCap*)(uintptr_t)e[3 + t->keyw]; /* captured earlier in this record */
        s_ost.refs++;
        return;
    }
    if (r->ncaps < sizeof(r->caps) / sizeof(r->caps[0])) {
        r->caps[r->ncaps++] = b;
        oh_pend_put(t, e, key, h, b);
        s_oh_lastcap = b;
    }
    s_ost.caps++;
}

/* The texture units' objects as tex_prepare leaves them, as copies (s_tex belongs to the render thread's setters). */
static void oh_tex_prepare(const PlatGpuState* st, C3D_Tex out[3]) {
    for (int u = 0; u < 3; u++) {
        const PlatGpuTexUnit* tu = &st->tex[u];
        if (tu->handle == 0 || tu->handle >= MAX_TEX || !s_tex[tu->handle].tex.data) {
            out[u] = s_blank_tex;
            continue;
        }
        C3D_Tex* t = &out[u];
        *t = s_tex[tu->handle].tex;
        plat_vt_note_use(&s_tex[tu->handle].tex); /* the SP draws never call C3D_TexBind: count the block as a bind for the tier */
        C3D_TexSetFilter(t, tu->mag_linear ? GPU_LINEAR : GPU_NEAREST, tu->min_linear ? GPU_LINEAR : GPU_NEAREST);
        C3D_TexSetFilterMipmap(t, tu->mip_linear && t->maxLevel != 0 ? GPU_LINEAR : GPU_NEAREST);
        C3D_TexSetLodBias(t, tu->lod_bias);
        C3D_TexSetWrap(t, (GPU_TEXTURE_WRAP_PARAM)tu->wrap_s, (GPU_TEXTURE_WRAP_PARAM)tu->wrap_t);
        if (s_one) {
            /* gxone: the lookup mode as tex_prepare sets it (the copy's mode bits are otherwise whatever the render
             * thread's setters left on the object) */
            t->param = (t->param & ~GPU_TEXTURE_MODE(7)) |
                       GPU_TEXTURE_MODE(u == 0 && tu->proj ? GPU_TEX_PROJECTION : GPU_TEX_2D);
        }
    }
}

/* direct_state on the recording side (gxone=2: every class is also checked against the id path, one_vfy) */
static int oh_state(const PlatGpuState* st) {
    u32 k[DK_MAX];
    int pix = 0;
    memcpy(k, st, 26 * 4);
    k[26] = st->fog_enable;
    k[27] = st->fog_enable ? st->fog_color : 0;
    int send = !(s_om.gpu_valid & 1) || memcmp(k, s_om.dkey[DC_TEV], DK_TEV * 4) != 0;
    if (send) {
        oh_block(DC_TEV, k);
        memcpy(s_om.dkey[DC_TEV], k, DK_TEV * 4);
    }
    if (s_one == 2) {
        one_vfy(DC_TEV, k, st, send);
    }
    C3D_Tex t[3];
    oh_tex_prepare(st, t);
    memcpy(k, t, sizeof(t));
    send = !(s_om.gpu_valid & 2) || memcmp(k, s_om.dkey[DC_TEX], DK_TEX * 4) != 0;
    if (send) {
        s_oh_dbg_st = st;
        oh_block(DC_TEX, k);
        s_oh_dbg_st = NULL;
        memcpy(s_om.dkey[DC_TEX], k, DK_TEX * 4);
    }
    if (s_one == 2) {
        one_vfy(DC_TEX, k, st, send);
    }
    memcpy(k, &st->alpha_test_enable, 16);
    memcpy(k + 4, &st->scissor_x0, 32);
    send = !(s_om.gpu_valid & 4) || memcmp(k, s_om.dkey[DC_PIX], DK_PIX * 4) != 0;
    if (send) {
        oh_block(DC_PIX, k);
        memcpy(s_om.dkey[DC_PIX], k, DK_PIX * 4);
        pix = 1;
        s_om.scissor_empty = scissor_rect_n(st, NULL);
    }
    if (s_one == 2) {
        one_vfy(DC_PIX, k, st, send);
    }
    s_om.gpu_valid = 7;
    return pix;
}

/* the entry the last uniform block needs, when the record's words have not set it yet */
static void oh_ent_flush(void) {
    if (s_om.ent_want >= 0 && s_om.ent_want != s_om.ent_gpu) {
        Record* r = oh_rec();
        r->now = (u32)(enc_write(r->ow + r->now, GPUREG_VSH_ENTRYPOINT, 0x7FFF0000u | s_ent_off[s_om.ent_want]) - r->ow);
        s_om.ent_gpu = s_om.ent_want;
        s_ost.entw++;
    }
}

static void oh_unif_flush(void) {
    if ((s_vg.pend[0] | s_vg.pend[1] | s_vg.pend[2]) == 0) {
        return;
    }
    Record* r = oh_rec();
    r->now = (u32)(oh_rows(r->ow + r->now, s_vg.pend) - r->ow);
    s_vg.pend[0] = s_vg.pend[1] = s_vg.pend[2] = 0;
}

static GPU_CULLMODE vsh_cull(u32 cull);
/* The attribute setup for `stream` and `layout` (the caller knows the GPU does not hold it): citro3d's block, or with
 * spgpu the one word that differs when only the stream changed. */
static void oh_lay(const void* stream, u32 layout) {
    if (s_spgpu && s_om.lay_valid && layout == s_om.v_layout && stream != NULL) {
        u32 pa = osConvertVirtToPhys(stream);
        if (pa != 0 && pa >= s_oh_base && ((pa - s_oh_base) & 15u) == 0) {
            Record* r = oh_rec();
            r->now = (u32)(enc_write(r->ow + r->now, GPUREG_ATTRIBBUFFER0_OFFSET, pa - s_oh_base) - r->ow);
            s_spg.layoff++;
            return;
        }
    }
    u32 k[DK_LAY] = {(u32)(uintptr_t)stream, layout};
    oh_block(DC_LAY, k);
    s_spg.layblk++;
}

static void oh_draw(const void* stream, u32 layout, u32 scales, u32 cull, const u16* idx, u32 count, int drawp, int merged) {
    if (!s_last_state_valid || count < 3) {
        s_ost.skipped++;
        return; /* the replay skips a draw before the record's first state */
    }
    int cls = oh_class(&s_last_state);
    if (drawp && !ixpool_ok(idx, count)) {
        if (cls != OHS_SCENE && s_om.after_scene) {
            oh_mark();
        }
        oh_stereo_after(cls, s_last_state.depth_write);
        s_ost.skipped++;
        return; /* outside the index pool: skipped by the replay (which logs it) */
    }
    if (merged) {
        if (s_om.packet != NULL) {
            s_om.packet[s_tpl_cnt] += count;
        }
        s_oh_idx_end += count;
        s_ost.merged++;
        return;
    }
    if (cls != OHS_SCENE && s_om.after_scene) {
        oh_mark();
    }
    Record* r;
    if (!s_om.vsh_mode) {
        s_om.vsh_mode = 1;
        s_om.c3d = 1;
        s_om.v_stream = NULL;
    }
    if (s_om.c3d) {
        oh_put(CMD_OH_FLUSH, 0);
        s_om.c3d = 0;
        s_ost.flushes++;
    }
    if (s_oh_state_pending || s_om.gpu_valid != 7) {
        if (s_one == 1 ? oh_state_one(&s_last_state) : oh_state(&s_last_state)) {
            s_om.v_cull = 0;
        }
        s_oh_state_pending = 0;
    }
    u32* packet = NULL;
    if (!s_om.scissor_empty) {
        if (!s_om.lay_valid || stream != s_om.v_stream || layout != s_om.v_layout) {
            oh_lay(stream, layout);
            s_om.lay_valid = 1;
            s_om.v_stream = stream;
            s_om.v_layout = layout;
        }
        if (scales != s_om.v_scales) {
            vsh_scales_rows(&s_vg, scales);
            s_om.v_scales = scales;
        }
        r = oh_rec();
        if (cull != s_om.v_cull) {
            r->now = (u32)(enc_write(r->ow + r->now, GPUREG_FACECULLING_CONFIG, (u32)vsh_cull(cull) & 3) - r->ow);
            s_om.v_cull = cull;
        }
        oh_ent_flush();
        oh_unif_flush();
        u32 pa = osConvertVirtToPhys(idx);
        if (pa < s_oh_base && plat_debug()) {
            fl_report(2, "flicker detector: draw dropped: its index array lies below the attribute buffer base (index physical address, base, indices)",
                      pa, s_oh_base, count);
        }
        if (pa >= s_oh_base && (s_onehop != 1 || plat_gpudump_draw_filter(s_frame_counter, s_om.seq, s_om.gdraw++))) {
            packet = r->ow + r->now;
            memcpy(packet, s_tpl, s_tpl_n * 4);
            packet[s_tpl_idx] = (pa - s_oh_base) | (u32)C3D_UNSIGNED_SHORT << 31;
            packet[s_tpl_cnt] = count;
            r->now += s_tpl_n;
            s_om.chunk_draws++;
            s_ost.draws++;
        }
    }
    oh_stereo_after(cls, s_last_state.depth_write);
    s_om.packet = packet;
    if (s_onehop == 1) {
        r = oh_rec();
        if (drawp == 1) {
            s_last_vdraw = NULL;
        } else {
            s_oh_md = (VshDraw){stream, layout, scales, cull, 0, 0};
            s_last_vdraw = &s_oh_md;
            s_oh_idx_end = idx + count;
        }
    }
}

/* Render thread: citro3d's `lit` and light count as the replay sets them (a change dirties citro3d). */
static void oh_apply_unif(s32 lit, s32 lcount) {
    if (lit >= 0 && s_uloc_lit >= 0) {
        vsh_bools_apply(lit);
    }
    if (lcount >= 0 && s_uloc_lit >= 0 && C3D_IVUnif[GPU_VERTEX_SHADER][s_uloc_lcount - 0x60] != IVec_Pack(lcount, 0, 1, 0)) {
        C3D_IVUnifSet(GPU_VERTEX_SHADER, s_uloc_lcount, lcount, 0, 1, 0);
        s_c3d_unif = 1;
    }
}

static C3D_AttrInfo s_oh_vai;
static C3D_BufInfo s_oh_vbi;
static C3D_Tex s_oh_ctex[3]; /* the objects a texture capture binds (citro3d keeps the pointers) */

/* Render thread: a CMD_OH_CAPTURE, as direct_block's capture. */
static void oh_capture(OhCap* b) {
    const OhCap* src = b->ref;
    if (src != NULL && src->n > 0) {
        cmd_put(src->res, src->n);
        s_orst.refs++;
        return;
    }
    RPHASE(8);
    s_cen_site = 1;
    c3d_flush();
    PlatGpuState st;
    memset(&st, 0, sizeof(st));
    switch (b->cls) {
    case DC_TEV:
        memcpy(&st, b->key, 26 * 4);
        st.fog_enable = (u8)b->key[26];
        st.fog_color = b->key[27];
        apply_tev(&st, 1);
        break;
    case DC_TEX: {
        memcpy(s_oh_ctex, b->key, sizeof(s_oh_ctex));
        C3D_Tex* p[3] = {&s_oh_ctex[0], &s_oh_ctex[1], &s_oh_ctex[2]};
        tex_bind3(p);
        break;
    }
    case DC_PIX:
        memcpy(&st.alpha_test_enable, b->key, 16);
        memcpy(&st.scissor_x0, b->key + 4, 32);
        apply_pix(&st, 1);
        break;
    default:
        vsh_apply_layout((const void*)(uintptr_t)b->key[0], b->key[1], &s_oh_vai, &s_oh_vbi);
        break;
    }
    u32 n = c3d_capture(s_cap, sizeof(s_cap) / 4);
    s_c3d_unif = 0;
    cmd_put(s_cap, n);
    if (src == NULL && n <= OH_CAPW && n <= s_otab[b->cls].capw) {
        memcpy(b->res, s_cap, n * 4);
        b->n = n;
    }
    s_orst.caps++;
    RPHASE(3);
}

/* Recording thread, when a record comes back: its captured words into the tables. */
static void oh_import(Record* r) {
    for (u32 i = 0; i < r->ncaps; i++) {
        OhCap* b = r->caps[i];
        if (b->encn != 0) {
            one_import(b);
        }
        DTab* t = &s_otab[b->cls];
        u32 h = dkey_hash(b->key, t->keyw);
        u32* e = dtab_find(t, b->key, h);
        if (b->n > 0 && b->n <= t->capw) {
            dtab_put(t, e, b->key, h, b->res, b->n);
        } else if (e != NULL && e[1] == OH_PENDING && e[3 + t->keyw] == (u32)(uintptr_t)b) {
            e[1] = 0; /* not kept (too large, or the record was dropped): captured again when next needed */
        }
    }
    r->ncaps = 0;
}

/* ---- switch gxone: class blocks by id (GX native step 2, docs/PORT_3DS_GX_NATIVE.md) ----
 * The front end interns each state class (TEV with the fog mode and colour, the texture units, the pixel pipeline
 * with viewport and scissor) at its draw boundary and gives the ids with the state (plat_gpu_set_state_one). An id
 * owns a block of PICA words that the port's own encoders (pica_enc.c) build once from the class's state region,
 * kept in linear memory, 16-byte aligned, handed out in order. Below the front end only ids are compared: the region
 * copy on an id change replaces plat_gpu_set_state_dirty's word compare, and at a draw a class goes out when its id
 * differs from the one the GPU holds, which replaces oh_state's key compares, oh_tex_prepare and the DTab hash.
 * gxone=1 copies the blocks into the record's words (COPY mode; gxonehop=1 is implied). gxone=2 writes the record as
 * gxonehop=1 does (keys, citro3d captures) and checks the id path beside it: every block the key path sends is
 * compared word for word with the id's block (with the kept words, or with the capture when the record comes back),
 * the id path's send decision with the key path's, and the regions of ids that did not change with the state given.
 * Texture blocks hold the objects' address, size and sampler words: a texture slot used again or texture data moved
 * (vramtex) bumps s_tex_epoch, and a block built in an older epoch is encoded again before it goes out. */
#define ONE_CLS 3
_Static_assert((int)DC_TEV == (int)PLAT_GPU_C_TEV && (int)DC_TEX == (int)PLAT_GPU_C_TEX &&
                   (int)DC_PIX == (int)PLAT_GPU_C_PIX,
               "class order");
_Static_assert(PICA_TEV_WORDS <= 44 && PICA_TEX_WORDS <= 32 && PICA_PIX_WORDS_MAX <= 48, "block strides");
static PicaEncFixed s_one_fx;
typedef struct {
    u32* mem;  /* cap blocks of stride words */
    u32* meta; /* per block: words | scissor empty << 8 */
    u32* ep;   /* per block: the texture epoch its words were built in (TEX) */
    u32 stride, cap, used, gen;
    int linear;
} OneStore;
static OneStore s_one_st[ONE_CLS];
static u32 s_one_cur[ONE_CLS]; /* the ids of the state given last (0: none, the class is encoded from the state) */
static struct {
    u32 built[ONE_CLS], sent[ONE_CLS], direct[ONE_CLS], reenc, resets[ONE_CLS], changes;
    u32 checks, bad, missed, stale, unver, logged;
} s_onec;
static const char* const k_one_name[ONE_CLS] = {"tev", "tex", "pix"};

void plat_tex_epoch_bump(void) { __atomic_add_fetch(&s_tex_epoch, 1, __ATOMIC_RELEASE); }
static inline u32 tex_epoch(void) { return __atomic_load_n(&s_tex_epoch, __ATOMIC_ACQUIRE); }

/* apply_tev's setters (det) as register values */
static u32 one_enc_tev(const PlatGpuState* st, u32* w) {
    PicaTevStage s[6];
    for (int i = 0; i < 6; i++) {
        u32* v = s[i].w;
        if (i < st->num_stages) {
            const PlatGpuTevStage* g = &st->stages[i];
            v[0] = (u32)g->src_rgb | (u32)g->src_alpha << 16;
            v[1] = ((u32)g->op_rgb & 0xFFFu) | ((u32)g->op_alpha & 0xFFFu) << 12;
            v[2] = (u32)g->func_rgb | (u32)g->func_alpha << 16;
            v[3] = g->constant;
            v[4] = (u32)g->scale_rgb | (u32)g->scale_alpha << 16;
        } else { /* C3D_TexEnvInit */
            v[0] = 0x000F000Fu;
            v[1] = 0;
            v[2] = 0;
            v[3] = 0xFFFFFFFFu;
            v[4] = 0;
        }
    }
    u32 bits = (st->fog_enable ? (u32)GPU_FOG : (u32)GPU_NO_FOG) | (st->buffer_input_rgb & 0xFu) << 8 |
               (st->buffer_input_alpha & 0xFu) << 12;
    return pica_enc_tev(w, s, bits, st->buffer_color, st->fog_enable ? st->fog_color : 0, &s_one_fx);
}

/* tex_prepare + tex_bind3 as register values (the objects as oh_tex_prepare copies them) */
static u32 one_enc_tex(const PlatGpuState* st, u32* w) {
    C3D_Tex t[3];
    oh_tex_prepare(st, t);
    PicaTexUnit u[3];
    for (int i = 0; i < 3; i++) {
        u[i] = (PicaTexUnit){t[i].border, t[i].dim, t[i].param, t[i].lodParam, osConvertVirtToPhys(t[i].data) >> 3,
                             (u32)t[i].fmt};
    }
    return pica_enc_tex(w, u, &s_one_fx);
}

/* apply_pix's setters (det) as register values */
static u32 one_enc_pix(const PlatGpuState* st, u32* w, int* sc_empty) {
    PicaPixIn in;
    memset(&in, 0, sizeof(in));
    in.alpha_test = (st->alpha_test_enable ? 1u : 0u) | ((u32)st->alpha_test_func & 7u) << 4 | (u32)st->alpha_test_ref << 8;
    if (st->blend_mode == 1) {
        in.alpha_blend = (u32)st->blend_eq_rgb | (u32)st->blend_eq_alpha << 8 | (u32)st->blend_src_rgb << 16 |
                         (u32)st->blend_dst_rgb << 20 | (u32)st->blend_src_alpha << 24 | (u32)st->blend_dst_alpha << 28;
    } else {
        in.alpha_blend = 0x01010000u; /* ADD, ADD, ONE, ZERO, ONE, ZERO */
    }
    in.logic_op = st->blend_mode == 2 ? st->logic_op : (u32)GPU_LOGICOP_COPY;
    in.blend_on = st->blend_mode != 2;
    u32 mask = (st->color_write & 0xFu) | (st->depth_write ? (u32)GPU_WRITE_DEPTH : 0);
    u32 func = st->depth_test ? st->depth_func : (u32)GPU_ALWAYS;
    in.depth_test = (st->depth_test || st->depth_write ? 1u : 0u) | (func & 7u) << 4 | mask << 8;
    in.zscale = st->depth_far - st->depth_near;
    in.zoffset = st->depth_far;
    float tx, ty, tw, th;
    efb_to_target_rect(st->viewport_x, st->viewport_y, st->viewport_w, st->viewport_h, &tx, &ty, &tw, &th);
    if (tx < 0) tx = 0;
    if (ty < 0) ty = 0;
    if (tw >= 1 && th >= 1) {
        in.viewport = 1;
        in.vx = (u32)tx;
        in.vy = (u32)ty;
        in.vw = (u32)tw;
        in.vh = (u32)th;
    }
    int sc[4];
    *sc_empty = scissor_rect_n(st, sc);
    if (!*sc_empty) {
        in.sc_mode = GPU_SCISSOR_NORMAL;
        in.sc_x0 = (u32)sc[0];
        in.sc_y0 = (u32)sc[1];
        in.sc_x1 = (u32)sc[2];
        in.sc_y1 = (u32)sc[3];
    } else { /* mode off, corners 0 (apply_pix's det path) */
        in.sc_mode = GPU_SCISSOR_DISABLE;
        in.sc_x1 = in.sc_y1 = 1;
    }
    return pica_enc_pix(w, &in, &s_one_fx);
}

static u32 one_enc(int c, const PlatGpuState* st, u32* w, int* sc_empty) {
    *sc_empty = 0;
    if (c == DC_TEV) {
        return one_enc_tev(st, w);
    }
    if (c == DC_TEX) {
        return one_enc_tex(st, w);
    }
    return one_enc_pix(st, w, sc_empty);
}

int plat_gpu_one_active(void) { return s_one; }

uint32_t plat_gpu_one_capacity(int cls) { return s_one && (u32)cls < ONE_CLS ? s_one_st[cls].cap : 0; }

uint32_t plat_gpu_one_block(int cls, const PlatGpuState* st) {
    PLAT_OWNER("plat_gpu_one_block");
    if (!s_one || (u32)cls >= ONE_CLS) {
        return 0;
    }
    OneStore* s = &s_one_st[cls];
    if (s->used >= s->cap) {
        return 0;
    }
    u32 i = s->used++;
    s->ep[i] = tex_epoch(); /* before the encoding reads the texture objects */
    int sce;
    u32 n = one_enc(cls, st, s->mem + (size_t)i * s->stride, &sce);
    s->meta[i] = n | (u32)sce << 8;
    s_onec.built[cls]++;
    return s->gen << 16 | (i + 1);
}

uint32_t plat_gpu_one_words(int cls, uint32_t id, uint32_t* dst) {
    if (!s_one || (u32)cls >= ONE_CLS) {
        return 0;
    }
    OneStore* s = &s_one_st[cls];
    u32 i = (id & 0xFFFFu) - 1;
    if (id == 0 || id >> 16 != s->gen || i >= s->used || (cls == DC_TEX && s->ep[i] != tex_epoch())) {
        return 0;
    }
    u32 n = s->meta[i] & 0xFFu;
    memcpy(dst, s->mem + (size_t)i * s->stride, n * 4);
    return n;
}

void plat_gpu_one_reset(int cls) {
    if (!s_one || (u32)cls >= ONE_CLS) {
        return;
    }
    OneStore* s = &s_one_st[cls];
    s->used = 0;
    s->gen = (s->gen + 1) & 0xFFFFu; /* no id of the old blocks equals a new one */
    s_one_cur[cls] = 0;
    s_om.held[cls] = 0;
    s_onec.resets[cls]++;
}

/* The words of class c for id (the state's region is the id's): the block's, encoded again first when it is a
 * texture block of an older epoch; without a valid id, encoded from the state. */
static u32 one_put(int c, u32 id, const PlatGpuState* st, u32* dst, u32 ep, int* sc_empty) {
    OneStore* s = &s_one_st[c];
    u32 i = (id & 0xFFFFu) - 1;
    s_onec.sent[c]++;
    if (c == DC_TEX) {
        /* a retained texture block is encoded once, so oh_tex_prepare sees a texture once, not once a frame: every
         * send of the block to the GPU counts as a bind for the tier (the census and the promotion read it) */
        for (int u = 0; u < 3; u++) {
            u32 h = st->tex[u].handle;
            if (h != 0 && h < MAX_TEX && s_tex[h].tex.data) {
                plat_vt_note_use(&s_tex[h].tex);
            }
        }
    }
    if (id == 0 || id >> 16 != s->gen || i >= s->used) {
        s_onec.direct[c]++;
        return one_enc(c, st, dst, sc_empty);
    }
    u32* b = s->mem + (size_t)i * s->stride;
    if (c == DC_TEX && s->ep[i] != ep) {
        int x;
        s->ep[i] = ep;
        s->meta[i] = one_enc(c, st, b, &x) | (u32)x << 8;
        s_onec.reenc++;
    }
    u32 n = s->meta[i] & 0xFFu;
    *sc_empty = (int)(s->meta[i] >> 8 & 1u);
    memcpy(dst, b, n * 4);
    return n;
}

/* oh_state with ids: a class goes out when the GPU does not hold its id (or its texture epoch) */
static int oh_state_one(const PlatGpuState* st) {
    int pix = 0;
    u32 ep = tex_epoch();
    for (int c = 0; c < ONE_CLS; c++) {
        u32 id = s_one_cur[c];
        if ((s_om.gpu_valid >> c & 1) && id != 0 && s_om.held[c] == id && (c != DC_TEX || s_om.held_ep == ep)) {
            continue;
        }
        Record* r = oh_rec();
        int sce;
        r->now += one_put(c, id, st, r->ow + r->now, ep, &sce);
        s_om.held[c] = id;
        if (c == DC_TEX) {
            s_om.held_ep = ep;
        }
        if (c == DC_PIX) {
            pix = 1;
            s_om.scissor_empty = sce;
        }
    }
    s_om.gpu_valid = 7;
    return pix;
}

/* ---- gxstereo=3: the stereo tail's start, written once at the record's end ----
 * In a stereo frame only the last mark splits the record; the marks before it did nothing at the replay but made the
 * model forget what the GPU holds, so the next draw sent the flush, 3 class blocks, the layout and the rows again.
 * With gxstereo=3 a mark leaves the model alone and keeps what it held (oh_tail_snap: the class block ids and texture
 * epoch, the layout key, the cull word, the rows, the fog LUT, the two uniforms of citro3d). At the record's end the
 * last mark gets its words: the rows and the fog LUT, citro3d's flush, the blocks of the held ids copied from the
 * store, the cull word, the layout block. These are the words the old mark and the first draw after it wrote, in
 * their order; the tail's draws were recorded against the model that did not forget, so they send only what they
 * change. A start that cannot be built (a store reset or a texture block encoded again since the mark, no layout
 * entry, no room) leaves the frame in mono (oh_split -1; counted). gxstereo=4 writes the marks as 0 and builds the
 * start beside them at the end; when the record comes back, st_verify compares it through the register model. */
#define OH_TAIL_BAD 0xFFFFFFFFu
static u32 oh_tail_build(u32* w0, u32 room, u32* n1, const OhCap** lay) {
    u32* w = w0;
    *lay = NULL;
    w = oh_rows_v(w, s_tm.rows_valid, s_tm.rows);
    if (s_tm.fog_valid) {
        w = enc_write(w, GPUREG_FOG_LUT_INDEX, 0);
        w = enc_add(w, GPUCMD_HEADER(0, 0xF, GPUREG_FOG_LUT_DATA0), s_tm.fog, 128);
    }
    *n1 = (u32)(w - w0);
    if (*n1 + 8 * 4 + 3 * 64 + 2 * OH_CAPW + 8 > room) {
        return OH_TAIL_BAD;
    }
    if (s_tm.gpu_valid == 7) {
        for (int c = 0; c < ONE_CLS; c++) {
            const OneStore* st = &s_one_st[c];
            u32 id = s_tm.held[c], i = (id & 0xFFFFu) - 1;
            if (id == 0 || id >> 16 != st->gen || i >= st->used || (c == DC_TEX && st->ep[i] != s_tm.held_ep)) {
                return OH_TAIL_BAD;
            }
            u32 n = st->meta[i] & 0xFFu;
            if (n > 64) {
                return OH_TAIL_BAD;
            }
            memcpy(w, st->mem + (size_t)i * st->stride, n * 4);
            w += n;
        }
        if (s_tm.v_cull != 0) {
            w = enc_write(w, GPUREG_FACECULLING_CONFIG, (u32)vsh_cull(s_tm.v_cull) & 3);
        }
    }
    if (s_tm.lay_valid) {
        u32 k[DK_LAY] = {(u32)(uintptr_t)s_tm.v_stream, s_tm.v_layout};
        DTab* t = &s_otab[DC_LAY];
        u32* e = dtab_find(t, k, dkey_hash(k, t->keyw));
        if (e == NULL) {
            return OH_TAIL_BAD;
        }
        if (e[1] != OH_PENDING) {
            if (e[1] == 0 || e[1] > OH_CAPW) {
                return OH_TAIL_BAD;
            }
            memcpy(w, e + 3 + t->keyw, e[1] * 4);
            w += e[1];
        } else if (e[4 + t->keyw] == s_om.seq) {
            *lay = (const OhCap*)(uintptr_t)e[3 + t->keyw]; /* captured earlier in this record: its words come at the replay */
        } else {
            return OH_TAIL_BAD;
        }
    }
    return (u32)(w - w0);
}

static void oh_tail_finish(Record* r) {
    u32 n1 = 0;
    const OhCap* lay = NULL;
    u32* w0 = r->ow + r->now; /* past the record's last list: nothing executes these words, the replay copies them */
    u32 n = r->now < s_oh_words ? oh_tail_build(w0, s_oh_words - r->now, &n1, &lay) : OH_TAIL_BAD;
    if (n == OH_TAIL_BAD) {
        s_gst.tail_bad++;
        if (s_gxstereo == 3) {
            r->oh_split = -1; /* the frame stays mono */
        }
        return;
    }
    if (s_gxstereo == 3) {
        OhMark* m = (OhMark*)(r->data + r->oh_split + sizeof(CmdHead));
        *m = (OhMark){m->lit, m->lcount, w0, n, n1, 1, lay};
        s_gst.tail_built++;
        s_gst.tail_words += n;
    } else {
        r->tv_w = w0;
        r->tv_n = n;
        r->tv_n1 = n1;
        r->tv_lay = lay;
        r->tv_off = r->oh_split;
        r->tv_full = s_tm.gpu_valid == 7 && s_tm.lay_valid;
    }
}

static void one_bad_log(int c, const char* what, const u32* ref, u32 rn, const u32* w, u32 n) {
    if (s_onec.logged >= 16) {
        return;
    }
    s_onec.logged++;
    u32 k = 0;
    while (k < rn && k < n && ref[k] == w[k]) {
        k++;
    }
    PLOG_W("gxone verify: frame %lu, %s block differs from %s (%lu words, encoder %lu) at word %lu: %08lx, encoder %08lx",
           (unsigned long)s_frame_counter, k_one_name[c], what, (unsigned long)rn, (unsigned long)n, (unsigned long)k,
           (unsigned long)(k < rn ? ref[k] : 0), (unsigned long)(k < n ? w[k] : 0));
}

/* gxone=2, in oh_state after class c: the id path's decision and words against the key path's */
static void one_vfy(int c, const u32* key, const PlatGpuState* st, int key_sends) {
    u32 id = s_one_cur[c];
    u32 ep = tex_epoch();
    int id_sends = !(s_om.gpu_valid >> c & 1) || id == 0 || s_om.held[c] != id || (c == DC_TEX && s_om.held_ep != ep);
    if (id_sends) {
        s_om.held[c] = id;
        if (c == DC_TEX) {
            s_om.held_ep = ep;
        }
    }
    if (key_sends && !id_sends) {
        s_onec.missed++;
        if (s_onec.logged < 16) {
            s_onec.logged++;
            PLOG_W("gxone verify: frame %lu, the %s key changed but its id %08lx did not", (unsigned long)s_frame_counter,
                   k_one_name[c], (unsigned long)id);
        }
    }
    if (!key_sends) {
        return;
    }
    u32 w[64];
    int sce;
    u32 n = one_put(c, id, st, w, ep, &sce);
    if (c == DC_PIX && sce != s_om.scissor_empty) {
        s_onec.bad++;
        if (s_onec.logged < 16) {
            s_onec.logged++;
            PLOG_W("gxone verify: frame %lu, pix block's empty-scissor flag %d, key path %d", (unsigned long)s_frame_counter,
                   sce, s_om.scissor_empty);
        }
    }
    DTab* t = &s_otab[c];
    u32* e = dtab_find(t, key, dkey_hash(key, t->keyw));
    if (e != NULL && e[1] != OH_PENDING && e[1] != 0) {
        s_onec.checks++;
        if (e[1] != n || memcmp(e + 3 + t->keyw, w, n * 4) != 0) {
            s_onec.bad++;
            one_bad_log(c, "the kept capture", e + 3 + t->keyw, e[1], w, n);
        }
    } else if (s_oh_lastcap != NULL && n <= sizeof(s_oh_lastcap->enc) / 4) {
        s_oh_lastcap->encn = n; /* compared with the capture when the record comes back (one_import) */
        memcpy(s_oh_lastcap->enc, w, n * 4);
    } else {
        s_onec.unver++;
    }
}

static void one_import(const OhCap* b) {
    if (b->n == 0) {
        s_onec.unver++;
        return;
    }
    s_onec.checks++;
    if (b->n != b->encn || memcmp(b->res, b->enc, b->n * 4) != 0) {
        s_onec.bad++;
        one_bad_log((int)b->cls, "citro3d's capture", b->res, b->n, b->enc, b->encn);
    }
}

/* the bytes of PlatGpuState each class's id stands for: TEV with the fog enable and colour, TEX, PIX with the
 * scissor, viewport and depth range (the fog LUT and its id travel apart, as with gxdirty) */
#define ONE_OFF_TEX offsetof(PlatGpuState, tex)
#define ONE_OFF_PIX offsetof(PlatGpuState, alpha_test_enable)
#define ONE_OFF_FOG offsetof(PlatGpuState, fog_enable)
#define ONE_OFF_LUT offsetof(PlatGpuState, fog_lut_id)
#define ONE_OFF_SCI offsetof(PlatGpuState, scissor_x0)
static const u16 k_one_rg[ONE_CLS][2][2] = {
    {{0, ONE_OFF_TEX}, {ONE_OFF_FOG, ONE_OFF_LUT}},
    {{ONE_OFF_TEX, ONE_OFF_PIX}, {0, 0}},
    {{ONE_OFF_PIX, ONE_OFF_FOG}, {ONE_OFF_SCI, sizeof(PlatGpuState)}},
};

static int one_rg_same(int c, const PlatGpuState* st) {
    for (int k = 0; k < 2; k++) {
        u32 a = k_one_rg[c][k][0], b = k_one_rg[c][k][1];
        if (b > a && memcmp((const u8*)&s_last_state + a, (const u8*)st + a, b - a) != 0) {
            return 0;
        }
    }
    return 1;
}

static void one_rg_copy(int c, const PlatGpuState* st) {
    for (int k = 0; k < 2; k++) {
        u32 a = k_one_rg[c][k][0], b = k_one_rg[c][k][1];
        if (b > a) {
            memcpy((u8*)&s_last_state + a, (const u8*)st + a, b - a);
        }
    }
}

void plat_gpu_set_state_one(const PlatGpuState* st, uint32_t regions, const uint32_t ids[3]) {
    if (s_one == 0) {
        plat_gpu_set_state_dirty(st, regions);
        return;
    }
    if (!s_last_state_valid) {
        plat_gpu_set_state(st); /* the record's first state goes whole */
        memcpy(s_one_cur, ids, sizeof(s_one_cur));
        return;
    }
    if ((regions & PLAT_GPU_R_PIX) && st->fog_enable) { /* the LUT as plat_gpu_set_state_dirty sends it */
        u32 id = st->fog_lut_id;
        u32 h = id != 0 ? 0 : fog_hash(st);
        if (id != 0 ? id != s_last_fog_id : h != s_last_fog_hash) {
            oh_fog(st->fog_lut);
            s_last_fog_hash = h;
            s_last_fog_id = id;
        }
        if (st->fog_lut_id == 0 || st->fog_lut_id != s_last_state.fog_lut_id) {
            memcpy(&s_last_state.fog_lut_id, &st->fog_lut_id, ONE_OFF_SCI - ONE_OFF_LUT);
        }
    }
    int changed = 0;
    for (int c = 0; c < ONE_CLS; c++) {
        if (s_one == 2) {
            /* the key path draws from s_last_state: every class is compared; a change under an unchanged id is stale */
            if (!one_rg_same(c, st)) {
                if (ids[c] != 0 && ids[c] == s_one_cur[c]) {
                    s_onec.stale++;
                    if (s_onec.logged < 16) {
                        s_onec.logged++;
                        PLOG_W("gxone verify: frame %lu, the %s region changed under the same id %08lx",
                               (unsigned long)s_frame_counter, k_one_name[c], (unsigned long)ids[c]);
                    }
                }
                one_rg_copy(c, st);
                changed = 1;
            }
            s_one_cur[c] = ids[c];
        } else if (ids[c] != s_one_cur[c] || ids[c] == 0) {
            one_rg_copy(c, st);
            s_one_cur[c] = ids[c];
            changed = 1;
        }
    }
    if (changed) {
        oh_event();
        s_oh_state_pending = 1;
        s_stats_frame.state_changes++;
        s_onec.changes++;
    }
}

static void one_log(u32 f) {
    PLOG_I("gxone frame %lu: per frame blocks built tev %lu tex %lu pix %lu, sent tev %lu tex %lu pix %lu (encoded at the "
           "draw %lu), tex re-encoded %lu, state changes %lu; resets %lu %lu %lu; verify checks %lu mismatches %lu missed "
           "%lu stale %lu not compared %lu",
           (unsigned long)s_frame_counter, (unsigned long)(s_onec.built[0] / f), (unsigned long)(s_onec.built[1] / f),
           (unsigned long)(s_onec.built[2] / f), (unsigned long)(s_onec.sent[0] / f), (unsigned long)(s_onec.sent[1] / f),
           (unsigned long)(s_onec.sent[2] / f),
           (unsigned long)((s_onec.direct[0] + s_onec.direct[1] + s_onec.direct[2]) / f), (unsigned long)(s_onec.reenc / f),
           (unsigned long)(s_onec.changes / f), (unsigned long)s_onec.resets[0], (unsigned long)s_onec.resets[1],
           (unsigned long)s_onec.resets[2], (unsigned long)s_onec.checks, (unsigned long)s_onec.bad,
           (unsigned long)s_onec.missed, (unsigned long)s_onec.stale, (unsigned long)s_onec.unver);
    u32 logged = s_onec.logged;
    memset(&s_onec, 0, sizeof(s_onec));
    s_onec.logged = logged;
}

/* Start-up: the float conversions against libctru's, citro3d's fixed context values, the block stores. */
static int one_init(void) {
    for (u32 i = 0; i < 8192; i++) {
        u32 b = i < 4096 ? (i * 0x9E3779B9u) ^ (i << 11) : (0x3A000000u + (i - 4096) * 0x00041000u) ^ ((i & 1) << 31);
        float v;
        memcpy(&v, &b, 4);
        if (pica_f24(v) != f32tof24(v) || pica_f31(v) != f32tof31(v)) {
            PLOG_W("gxone: the float encoders differ from libctru's at %08lx (f24 %08lx/%08lx, f31 %08lx/%08lx): off",
                   (unsigned long)b, (unsigned long)pica_f24(v), (unsigned long)f32tof24(v), (unsigned long)pica_f31(v),
                   (unsigned long)f32tof31(v));
            return 0;
        }
    }
    /* __C3D_Context fields (citro3d 1.7.1, from the disassembly): texEnvBuf +412, texConfig +272, texShadow +276,
     * effect: fragOpMode +216, fragOpShadow +220, earlyDepth +234 (byte), earlyDepthFunc +235 (byte), earlyDepthRef
     * +236, stencilTest +244, stencilOp +248, blendClr +256 */
    const u8* cb = (const u8*)__C3D_Context;
    s_one_fx.texenv_buf_hi = __C3D_Context[103] & 0xFFFE0000u;
    s_one_fx.tex_cfg_hi = __C3D_Context[68] & ~0x10007u;
    s_one_fx.tex_shadow = __C3D_Context[69];
    s_one_fx.fragop_lo = __C3D_Context[54] & ~0xFF00u;
    s_one_fx.fragop_shadow = __C3D_Context[55];
    s_one_fx.early_depth = cb[234];
    s_one_fx.early_func = cb[235];
    s_one_fx.early_ref = __C3D_Context[59];
    s_one_fx.stencil_test = __C3D_Context[61];
    s_one_fx.stencil_op = __C3D_Context[62];
    s_one_fx.blend_color = __C3D_Context[64];
    static const u16 k_cap[ONE_CLS] = {512, 1024, 512};
    static const u16 k_stride[ONE_CLS] = {44, 32, 48};
    u32 kb = 0;
    int heap = 0;
    for (int c = 0; c < ONE_CLS; c++) {
        OneStore* s = &s_one_st[c];
        s->cap = k_cap[c];
        s->stride = k_stride[c];
        size_t bytes = (size_t)s->cap * s->stride * 4;
        s->mem = linearMemAlign(PLAT_GPU_PADDED(bytes), 16);
        s->linear = s->mem != NULL;
        if (s->mem != NULL) {
            plat_gpu_pad_tail(s->mem, (u32)bytes);
        }
        if (s->mem == NULL) {
            s->mem = memalign(16, bytes); /* COPY mode reads them with the CPU only */
            heap = 1;
        }
        s->meta = calloc(s->cap, 4);
        s->ep = calloc(s->cap, 4);
        if (s->mem == NULL || s->meta == NULL || s->ep == NULL) {
            PLOG_W("gxone: no memory for the class blocks: off");
            return 0;
        }
        kb += (u32)(bytes >> 10);
    }
    PLOG_I("gxone=%d: class blocks by id, own encoders (%lu KB of blocks%s); fixed: texenv %08lx texcfg %08lx shadow %08lx "
           "fragop %08lx %08lx early %lu %lu %lu stencil %08lx %08lx blend colour %08lx",
           s_one, (unsigned long)kb, heap ? ", some in the heap" : ", linear memory",
           (unsigned long)s_one_fx.texenv_buf_hi, (unsigned long)s_one_fx.tex_cfg_hi, (unsigned long)s_one_fx.tex_shadow,
           (unsigned long)s_one_fx.fragop_lo, (unsigned long)s_one_fx.fragop_shadow, (unsigned long)s_one_fx.early_depth,
           (unsigned long)s_one_fx.early_func, (unsigned long)s_one_fx.early_ref, (unsigned long)s_one_fx.stencil_test,
           (unsigned long)s_one_fx.stencil_op, (unsigned long)s_one_fx.blend_color);
    return 1;
}

/* ---- switch gxchunk: batch chunks and the frame list (GX native step 3, docs/PORT_3DS_GX_NATIVE.md) ----
 * Requires gxone=1 (so gxonehop=1: the game thread writes the shader path's words, the frame list).
 *  - Batch chunks: a gxbatch batch (a run of DRAWP draws under one vertex state) gets one chunk, built once by
 *    plat_gpu_chunk_build: per draw the attribute setup when it changes (the layout block's kept words), the four
 *    scale rows when they change (the same 32-bit values vsh_scales_rows makes), the cull word (first draw), the draw
 *    packet with the index address (offset from the attribute base) and count. 16-byte aligned and padded, in a
 *    plat/memplace placement ("gx chunks", linear memory by default). An id is the store's generation and an index:
 *    plat_gpu_chunk_draw checks it with one compare; a full store starts again (every id becomes invalid, each batch
 *    builds again at its next use).
 *  - Frame list: the record's word arena (the gxonehop words) is a placement too ("gx frame list", 2 x gxonehopkb,
 *    linear memory by default; QTM only with place=gx_frame_list:qtm and qtmgpu, which needs the cb_qtm probe).
 *    At a chunk use the game thread does what oh_draw does before the first draw (stereo mark, flush, the class
 *    blocks whose ids the GPU does not hold), writes the pending uniform rows, then copies the chunk's words (COPY
 *    mode; the last draw's count patched for a batch called in part).
 *  - Each run of words ends with citro3d's split end (pica_enc_list_end): the render thread submits it as a command
 *    list of its own (GX_ProcessCommandList into citro3d's GX queue, after citro3d's pending words as their own
 *    list), and does only the citro3d work between runs. With the queue near full (20 of 32 entries) it copies the
 *    run into citro3d's buffer as gxonehop=1 does.
 *  - Flushes: C3D_FrameEnd(0) flushes the whole linear heap before the queue runs: that one flush per record covers
 *    the frame list. Outside linear memory (place=) the render thread flushes the frame list once per record.
 *  - GPU reset: every record starts with no held id (oh_record_start), the reset is applied at a record's start.
 *  - gxchunk=2: at every chunk use the per-draw words (what gxchunk=0 would write) are built beside it, and when the
 *    record comes back both word streams go through a register-file model (pica_model.c), compared at every draw. */
#define CK_MAX_DRAWS 64u
#define CK_DRAW_WORDS (OH_CAPW + 32u + 2u + 32u) /* a layout block, 4 scale rows (4 runs at most), cull, a packet */
#define CK_VREG 4096u                            /* gxchunk=2: chunk uses per record */
#define CK_VEND 16384u                           /* gxchunk=2: chunk draws per record */
typedef struct CkReg {
    u32 a0, b0, nd, e; /* start in ow and in ckref, draws, first pair in ckend */
    u32 call;          /* gxcall: 1 + its index in r->calls (the draw ends in ckend are then in the chunk); 0: copied */
} CkReg;
typedef struct {
    u32 off;  /* word offset in s_ck.mem */
    u32 cull; /* the GX cull mode the chunk's cull word is for */
    u16 nd, d0;
    u32 callw; /* gxcall: the words a call fetches (16-byte padded, then the return) */
    u16 lay_n, sc_n; /* gxckheld: the first draw's layout block and scale-row words (the cull word and packet follow) */
    u8 arena, half;  /* mapgpu: the chunk's vertices and indices are copies in the map arena's half (0: the stream's own) */
    u16 nlay, nfix, nfix0; /* the layout blocks in the chunk, the fixed attributes they set, those of the first block (counters) */
    u32 layw, scw;   /* the words of those blocks, of the scale rows (mapgpu counters) */
} CkHdr;
typedef struct {
    u16 end, cnt;  /* words up to the end of this draw's packet; the offset of its count word */
    u32 nidx, cum; /* its indices (trimmed), those of the draws up to it */
    const void* stream;
    u32 layout, scales;
    const u16* idx;
    u32 gc; /* mapgpu: the indices of this draw's packet up to this member (draws merged into one packet share `end`, `cnt`) */
} CkDraw;
static struct {
    u32* mem;
    u32 cap, used; /* words */
    CkHdr* h;
    CkDraw* d;
    u32 hcap, hused, dcap, dused, gen;
    u32 smask[3]; /* the scale rows */
    /* gxcall: the store is two halves (mem and cap are the one in use); a half the GPU may still read (a call to it in
     * the last 3 presented frames) is not started again */
    u32* mem0;
    u32 phys; /* physical address of mem */
    u32 half, hep[2], callp[2];
    u8 called[2];
} s_ck;
static VUnif s_ck_vu, s_ck_rvu; /* scratch rows: the chunk's, gxchunk=2's per-draw words */
/* switch gxckheld (temporary A/B, docs/PORT_3DS_KSLOW.md): a copied chunk sends its head (the first draw's layout
 * block, scale rows and cull word) only where oh_draw would. Counters: uses, layout blocks and cull words not sent,
 * head words not sent (the scale rows counted whole), scale rows that did go out (they changed). */
static int s_ckheld;
static struct {
    u32 uses, lay, cull, words, rows;
} s_ckhst;
static struct {
    u32 built, notnow, never, resets, uses, stale, draws, words;
    u32 subs, subcopy, splits; /* render thread */
    u32 vchecks, vdiffer, vone, vunres, vover, logged;
    u32 calls, callcopy, waits, ccopy, vcalls, vcbad; /* gxcall */
} s_ckst;
static PicaModel *s_ck_ma, *s_ck_mb;

int plat_gpu_chunk_active(void) { return s_chunk; }
uint32_t plat_gpu_words_now(void) { return s_rec[s_cur].now + s_rec[s_cur].used / 4u; }

/* n less its remainder mod 3 (whole triangles), without a divide */
static inline u32 trim3(u32 n) { return (u32)(((u64)n * 0xAAAAAAABull) >> 33) * 3u; }

#define MA_LAYS 24
typedef struct {
    u32 layout, n;
    u32 w[OH_CAPW];
} MaLay;
static struct {
    int on;
    u8* mem[2];
    u32 phys[2];
    u32 cap;  /* usable bytes of a half (its last 256 bytes are the GPU's read-ahead) */
    u32 half, used, region;
    u32 last_use[2];
    u8 busy[2];
    u8 key[2]; /* the addresses are the halves' stream keys (s_om.v_stream) */
    MaLay lay[2][MA_LAYS];
    u32 nlay[2];
    char tier[12];
} s_ma;
static struct {
    u32 uses, draws, idx, lay_blocks, lay_words, fix, scale_words, cull_words; /* per use, what is sent */
    u32 adj, uses_total, built, arena_chunks, full, nolay, patchfail, waits, merged, vcheck, vbad, vbad_logged, copied_v, copied_i;
    u32 cdraws, cidx, cverts, creg[3]; /* chunks in the store: draws, indices, vertices (index ranges), stream region (linear, VRAM, QTM) */
    u32 lay_hist[8], lay_hist_n[8], lay_hist_v[8], lay_hist_d[8];
    u32 lay_hist_cnt;
} s_mst;
static u32 s_ma_end; /* the record's word count after the last chunk use */
static int s_ma_wanted; /* switch mapgpu was 1 (the arena may still be off: no memory) */

/* 0: the store cannot start again yet (gxcall: the other half was called in the last 3 presented frames) */
static int ck_reset(void) {
    if (s_call) {
        u32 nh = s_ck.half ^ 1u;
        if (s_ck.called[nh] && plat_gpu_present_count() - s_ck.callp[nh] < 3u) {
            s_ckst.waits++;
            return 0;
        }
        s_ck.half = nh;
        s_ck.called[nh] = 0;
        s_ck.hep[nh]++;
        s_ck.mem = s_ck.mem0 + nh * s_ck.cap;
        s_ck.phys = osConvertVirtToPhys(s_ck.mem);
    }
    if (s_ma.on) {
        /* mapgpu: the other half of the arena, when the GPU is done with it (every chunk of this half dies here) */
        u32 nh = s_ma.half ^ 1u;
        if (s_ma.busy[nh] && plat_gpu_present_count() - s_ma.last_use[nh] < 3u) {
            s_ckst.waits++;
            s_mst.waits++;
            return 0;
        }
        s_ma.half = nh;
        s_ma.busy[nh] = 0;
        s_ma.used = 0;
        s_mst.cdraws = s_mst.cidx = s_mst.cverts = 0;
        s_mst.creg[0] = s_mst.creg[1] = s_mst.creg[2] = 0;
        memset(s_mst.lay_hist_d, 0, sizeof(s_mst.lay_hist_d));
        memset(s_mst.lay_hist_v, 0, sizeof(s_mst.lay_hist_v));
        memset(s_mst.lay_hist_n, 0, sizeof(s_mst.lay_hist_n));
    }
    s_ck.used = s_ck.hused = s_ck.dused = 0;
    s_ck.gen = (s_ck.gen + 1) & 0xFFFFu;
    if (s_ck.gen == 0) {
        s_ck.gen = 1;
    }
    s_ckst.resets++;
    return 1;
}

/* The kept layout block of (stream, layout); NULL while its capture is pending or not made yet. */
static const u32* ck_lay(const void* stream, u32 layout, u32* n) {
    DTab* t = &s_otab[DC_LAY];
    u32 k[DK_LAY] = {(u32)(uintptr_t)stream, layout};
    u32* e = dtab_find(t, k, dkey_hash(k, DK_LAY));
    if (e == NULL || e[1] == OH_PENDING || e[1] == 0) {
        return NULL;
    }
    *n = e[1];
    return e + 3 + t->keyw;
}

/* All four scale rows of `scales`, as oh_rows writes rows */
static u32* ck_scales(u32* w, u32 scales) {
    vunif_reset_u(&s_ck_vu);
    s_ck_vu.pend[0] = s_ck_vu.pend[1] = s_ck_vu.pend[2] = 0;
    vsh_scales_rows(&s_ck_vu, scales);
    return oh_rows_u(w, s_ck_vu.pend, &s_ck_vu);
}

/* C3D_DrawElements' packet for u16 triangles at idx */
static u32* ck_packet(u32* w, const u16* idx, u32 count) {
    memcpy(w, s_tpl, s_tpl_n * 4);
    w[s_tpl_idx] = (osConvertVirtToPhys(idx) - s_oh_base) | (u32)C3D_UNSIGNED_SHORT << 31;
    w[s_tpl_cnt] = count;
    return w + s_tpl_n;
}

/* ---- switch mapgpu: the map arena (docs/PORT_3DS_GPUCOST.md, "Native map GPU cost") ----
 * A batch chunk's draws read their vertices and indices from the stream segments and the index pool (linear memory,
 * one ATTRIBBUFFER0_OFFSET per stream, one INDEXBUFFER_CONFIG per draw). With mapgpu=1 a chunk is built from copies
 * of what its draws read, in one arena: per draw the vertices its indices reach (a range) and the indices less the
 * range's first vertex. The arena has one ATTRIBBUFFERS_LOC (its base) and one ATTRIBBUFFER0_OFFSET (0), so the
 * attribute-buffer block (citro3d's words for a layout, patched for the arena) is sent when the layout changes, never
 * for a change of stream; a draw changes only INDEXBUFFER_CONFIG and NUMVERTICES (its indices are made for the arena:
 * the vertex index in the arena, no GPUREG_VERTEX_OFFSET: the hardware does not add it to indexed draws). The arena is two halves in a placement ("map arena": QTM on the console when
 * it has room, else linear memory; linear in an emulator, whose GPU cannot read QTM). A store reset flips the half
 * (every chunk dies with it) and waits until the GPU is done with the half it takes (3 presented frames after its last
 * use). A chunk the arena has no room for is built as before. Draws of one chunk with the same layout and scale rows
 * whose index ranges follow each other in memory are one packet (the members keep their `end` and `cnt`; the count
 * of a partial call is patched from `gc`). */
static inline u32 ma_region(const void* p) {
    u32 pa = osConvertVirtToPhys(p);
    return pa >= 0x18000000u && pa < 0x18600000u ? 1u : (pa >= 0x1F000000u && pa < 0x1F400000u ? 2u : 0u);
}

/* citro3d's attribute-buffer block scanned: fixed attributes set */
static u32 ma_count_fix(const u32* w, u32 n) {
    u32 c = 0;
    for (u32 p = 0; p + 1 < n;) {
        u32 h = w[p + 1];
        c += (h & 0xFFFFu) == GPUREG_FIXEDATTRIB_INDEX;
        p += (2u + ((h >> 20) & 0x7FFu) + 1u) & ~1u;
    }
    return c;
}

/* The layout block for the arena half: the words of a block captured for a real stream, with ATTRIBBUFFERS_LOC
 * (written once, base >> 3) and the offset of buffer 0 (the first parameter of the incremental run at
 * ATTRIBBUFFER0_OFFSET) patched. NULL: not made yet (lw == NULL) or the block is not in the expected shape. */
static const u32* ma_lay(u32 half, u32 layout, const u32* lw, u32 ln, u32* out_n) {
    for (u32 i = 0; i < s_ma.nlay[half]; i++) {
        if (s_ma.lay[half][i].layout == layout) {
            *out_n = s_ma.lay[half][i].n;
            return s_ma.lay[half][i].w;
        }
    }
    if (lw == NULL || s_ma.nlay[half] >= MA_LAYS || ln > OH_CAPW) {
        return NULL;
    }
    MaLay* m = &s_ma.lay[half][s_ma.nlay[half]];
    memcpy(m->w, lw, ln * 4);
    int loc = 0, off = 0;
    for (u32 p = 0; p + 1 < ln;) {
        u32 h = m->w[p + 1];
        u32 reg = h & 0xFFFFu;
        if (reg == GPUREG_ATTRIBBUFFERS_LOC && !loc) {
            if ((m->w[p] & 0x0FFFFFFFu) != ((s_oh_base >> 3) & 0x0FFFFFFFu)) {
                s_mst.patchfail++;
                return NULL;
            }
            m->w[p] = (m->w[p] & ~0x0FFFFFFFu) | ((s_ma.phys[half] >> 3) & 0x0FFFFFFFu);
            loc = 1;
        } else if (reg == GPUREG_ATTRIBBUFFER0_OFFSET && !off && (h >> 31) != 0) {
            m->w[p] = 0;
            off = 1;
        }
        p += (2u + ((h >> 20) & 0x7FFu) + 1u) & ~1u;
    }
    if (!loc || !off) {
        s_mst.patchfail++;
        return NULL;
    }
    m->layout = layout;
    m->n = ln;
    *out_n = ln;
    s_ma.nlay[half]++;
    return m->w;
}

/* C3D_DrawElements' packet for u16 triangles at byte offset ioff of the arena */
static u32* ck_packet_a(u32* w, u32 ioff, u32 count) {
    memcpy(w, s_tpl, s_tpl_n * 4);
    w[s_tpl_idx] = ioff | (u32)C3D_UNSIGNED_SHORT << 31;
    w[s_tpl_cnt] = count;
    return w + s_tpl_n;
}

/* The arena's room for the draws as the build will place them (groups i..j-1 in one packet: mrg[j]), 1 when they fit
 * and every vertex index stays under 65536; vmin and vmax per draw */
static int ma_plan(const PlatGpuChunkDraw* d, u32 n, const u32* c, const u32* mrg, u32* vmin, u32* vmax) {
    u32 used = s_ma.used;
    for (u32 i = 0; i < n; i++) {
        u32 lo = 0xFFFFu, hi = 0;
        for (u32 k = 0; k < c[i]; k++) {
            u32 x = d[i].idx[k];
            lo = x < lo ? x : lo;
            hi = x > hi ? x : hi;
        }
        vmin[i] = lo;
        vmax[i] = hi;
    }
    for (u32 i = 0; i < n;) {
        u32 j = i + 1, lo = vmin[i], hi = vmax[i], ct = c[i];
        while (j < n && mrg[j]) {
            lo = vmin[j] < lo ? vmin[j] : lo;
            hi = vmax[j] > hi ? vmax[j] : hi;
            ct += c[j];
            j++;
        }
        u32 stride = PLAT_VSH_STRIDE(d[i].layout);
        u32 voff = ((used + stride - 1u) / stride) * stride;
        u32 nv = hi - lo + 1u;
        if (voff / stride + nv > 0xFFFFu) {
            s_mst.full++;
            return 0;
        }
        used = ((voff + nv * stride + 15u) & ~15u) + ct * 2u;
        if (used + 64u > s_ma.cap) {
            s_mst.full++;
            return 0;
        }
        i = j;
    }
    return 1;
}

__attribute__((optimize("Os"))) uint32_t plat_gpu_chunk_build(const PlatGpuChunkDraw* d, uint32_t n, uint32_t cull) {
    PLAT_OWNER("plat_gpu_chunk_build");
    if (!s_chunk || n == 0 || n > CK_MAX_DRAWS) {
        s_ckst.never++;
        return PLAT_GPU_CHUNK_NEVER;
    }
    u32 cn[CK_MAX_DRAWS];
    for (u32 i = 0; i < n; i++) {
        u32 c = trim3(d[i].nidx);
        cn[i] = c;
        const u8* lo = (const u8*)d[i].idx;
        if (d[i].stream == NULL || lo == NULL || c < 3 || PLAT_VSH_STRIDE(d[i].layout) == 0 ||
            !ixpool_ok(d[i].idx, c) ||
            osConvertVirtToPhys(d[i].idx) < s_oh_base) {
            s_ckst.never++;
            return PLAT_GPU_CHUNK_NEVER; /* a draw plat_gpu_vsh_drawp would skip: stays on the per-draw path */
        }
    }
    if (s_ck.hused >= s_ck.hcap || s_ck.dused + n > s_ck.dcap ||
        s_ck.used + n * CK_DRAW_WORDS + 4 + PICA_RET_WORDS > s_ck.cap) {
        if (!ck_reset()) {
            s_ckst.notnow++;
            return 0; /* gxcall: the GPU may still read the other half; the batch tries again at its next full use */
        }
        if (s_ck.used + n * CK_DRAW_WORDS + 4 + PICA_RET_WORDS > s_ck.cap) {
            s_ckst.never++;
            return PLAT_GPU_CHUNK_NEVER;
        }
    }
    /* mapgpu: the arena, when every layout of the chunk has its block and the arena has room */
    u32 vmin[CK_MAX_DRAWS] = {0}, vmax[CK_MAX_DRAWS] = {0}, mrg[CK_MAX_DRAWS] = {0};
    int ar = 0;
    const u32 used0 = s_ma.used;
    for (u32 i = 1; i < n && s_ma_wanted; i++) {
        mrg[i] = d[i].layout == d[i - 1].layout && d[i].scales == d[i - 1].scales && d[i].stream == d[i - 1].stream &&
                 cn[i - 1] == d[i - 1].nidx && d[i].idx == d[i - 1].idx + cn[i - 1];
    }
    if (s_ma.on) {
        ar = ma_plan(d, n, cn, mrg, vmin, vmax);
        for (u32 i = 0; i < n && ar; i++) {
            u32 ln;
            if (ma_lay(s_ma.half, d[i].layout, NULL, 0, &ln) == NULL) {
                const u32* lw = ck_lay(d[i].stream, d[i].layout, &ln);
                if (lw == NULL) {
                    s_ckst.notnow++;
                    s_mst.nolay++;
                    return 0; /* the attribute setup is captured first (per-draw path), then the chunk is built */
                }
                if (ma_lay(s_ma.half, d[i].layout, lw, ln, &ln) == NULL) {
                    ar = 0;
                }
            }
        }
        if (ar == 0 && s_mst.patchfail != 0 && s_mst.patchfail < 3) {
            PLOG_W("mapgpu: a layout block is not in the expected shape (ATTRIBBUFFERS_LOC, ATTRIBBUFFER0_OFFSET): "
                   "chunks stay on the streams");
        }
    }
    u32* w0 = s_ck.mem + s_ck.used;
    u32* w = w0;
    CkDraw* cd = s_ck.d + s_ck.dused;
    u32 cum = 0, lay_n = 0, sc_n = 0, nlay = 0, nfix = 0, nfix0 = 0, layw = 0, scw = 0;
    u32 prev_layout = 0xFFFFFFFFu;
    const void* prev_stream = NULL;
    for (u32 i = 0; i < n;) {
        u32 j = i + 1; /* the group i..j-1 is one packet */
        u32 ctot = cn[i];
        while (j < n && mrg[j]) {
            ctot += cn[j];
            j++;
        }
        const void* key = ar ? (const void*)&s_ma.key[s_ma.half] : d[i].stream;
        if (i == 0 || key != prev_stream || d[i].layout != prev_layout) {
            u32 ln;
            const u32* lw = ar ? ma_lay(s_ma.half, d[i].layout, NULL, 0, &ln) : ck_lay(d[i].stream, d[i].layout, &ln);
            if (lw == NULL) {
                s_ckst.notnow++;
                return 0; /* the attribute setup is captured first (per-draw path), then the chunk is built */
            }
            memcpy(w, lw, ln * 4);
            w += ln;
            nlay++;
            layw += ln;
            u32 fx = ma_count_fix(lw, ln);
            nfix += fx;
            if (i == 0) {
                lay_n = ln;
                nfix0 = fx;
            }
            prev_layout = d[i].layout;
            prev_stream = key;
        }
        if (i == 0 || d[i].scales != d[i - 1].scales) {
            u32* ws = w;
            w = ck_scales(w, d[i].scales);
            scw += (u32)(w - ws);
            if (i == 0) {
                sc_n = (u32)(w - ws);
            }
        }
        if (i == 0) {
            w = enc_write(w, GPUREG_FACECULLING_CONFIG, (u32)vsh_cull(cull) & 3);
        }
        u32 at = (u32)(w - w0);
        const void* skey = d[i].stream;
        if (ar) {
            /* copy the vertices the group's indices reach and the indices less the first vertex */
            u32 lo = vmin[i], hi = vmax[i];
            for (u32 k = i + 1; k < j; k++) {
                lo = vmin[k] < lo ? vmin[k] : lo;
                hi = vmax[k] > hi ? vmax[k] : hi;
            }
            u32 stride = PLAT_VSH_STRIDE(d[i].layout);
            u32 nv = hi - lo + 1u;
            u32 voff = ((s_ma.used + stride - 1u) / stride) * stride; /* a multiple of the stride: a whole vertex index */
            u32 vo = voff / stride;
            u8* dst = s_ma.mem[s_ma.half];
            const u8* src = (const u8*)d[i].stream + lo * stride;
            memcpy(dst + voff, src, nv * stride);
            u32 ioff = (voff + nv * stride + 15u) & ~15u;
            u16* di = (u16*)(dst + ioff);
            const u16* si = d[i].idx;
            for (u32 k = 0; k < ctot; k++) {
                di[k] = (u16)(si[k] - lo + vo);
            }
            s_ma.used = ioff + ctot * 2u;
            s_mst.copied_v += nv;
            s_mst.copied_i += ctot;
            /* verify the copy: every index reaches the same vertex bytes */
            for (u32 k = 0; k < ctot; k++) {
                s_mst.vcheck++;
                s_mst.vbad += memcmp((const u8*)d[i].stream + (u32)si[k] * stride, dst + (u32)di[k] * stride, stride) != 0;
            }
            if (s_mst.vbad != 0 && s_mst.vbad_logged++ < 4) {
                PLOG_E("mapgpu verify: a copied vertex differs from its stream (%lu of %lu checks, layout %08lx)",
                       (unsigned long)s_mst.vbad, (unsigned long)s_mst.vcheck, (unsigned long)d[i].layout);
            }
            w = ck_packet_a(w, ioff, ctot);
            skey = key;
        } else {
            w = ck_packet(w, d[i].idx, ctot);
        }
        u32 gc = 0;
        for (u32 k = i; k < j; k++) {
            gc += cn[k];
            cum += cn[k];
            cd[k] = (CkDraw){(u16)(w - w0), (u16)(at + s_tpl_cnt), cn[k], cum, skey, d[k].layout, d[k].scales, d[k].idx, gc};
        }
        s_mst.merged += j - i - 1;
        /* the chunk store's census (chunks as they stand): draws, indices, vertices of the index ranges, where the stream is */
        {
            u32 lo = 0xFFFFu, hi = 0;
            for (u32 k = i; k < j; k++) {
                for (u32 q = 0; q < cn[k]; q++) {
                    u32 x = d[k].idx[q];
                    lo = x < lo ? x : lo;
                    hi = x > hi ? x : hi;
                }
            }
            u32 nvc = hi - lo + 1u;
            s_mst.cdraws += 1;
            s_mst.cidx += ctot;
            s_mst.cverts += nvc;
            s_mst.creg[ma_region(d[i].stream)] += nvc;
            u32 lay = d[i].layout, h;
            for (h = 0; h < s_mst.lay_hist_cnt && s_mst.lay_hist[h] != lay; h++) {
            }
            if (h == s_mst.lay_hist_cnt && h < 8) {
                s_mst.lay_hist[h] = lay;
                s_mst.lay_hist_cnt++;
            }
            if (h < 8) {
                s_mst.lay_hist_d[h] += 1;
                s_mst.lay_hist_v[h] += nvc;
                s_mst.lay_hist_n[h] += ctot;
            }
        }
        i = j;
    }
    u32 nw = (u32)(w - w0);
    if (nw & 3u) { /* 16-byte padding: a write with byte mask 0 (does nothing) */
        w = enc_write(w, GPUREG_FACECULLING_CONFIG, 0);
        w[-1] &= ~0xF0000u;
        nw += 2;
    }
    CkHdr* h = &s_ck.h[s_ck.hused];
    *h = (CkHdr){s_ck.used, cull, (u16)n, (u16)s_ck.dused, 0, (u16)lay_n, (u16)sc_n, (u8)ar, (u8)s_ma.half,
                 (u16)nlay, (u16)nfix, (u16)nfix0, layw, scw};
    if (ar) {
        s_ma.busy[s_ma.half] = 1;
        s_ma.last_use[s_ma.half] = plat_gpu_present_count();
        s_mst.arena_chunks++;
        if (s_ma.region == 0) {
            plat_gpu_clean(s_ma.mem[s_ma.half] + used0, s_ma.used - used0); /* outside linear memory nothing flushes it before the draw */
        }
    }
    s_ck.used += nw;
    if (s_call) {
        u32 rw = pica_enc_ret(w); /* gxcall: the return; a copy writes only the words up to the last packet */
        s_ck.used += rw;
        h->callw = nw + rw;
    }
    s_ck.dused += n;
    s_ckst.built++;
    s_mst.built++;
    return s_ck.gen << 16 | ++s_ck.hused;
}

/* gxchunk=2: the per-draw words oh_draw would write for the chunk's draws from here (s_om and s_vg before the pending
 * rows go out), into the record's ckref. The region (NULL: not compared). */
static CkReg* ck_ref(Record* r, const CkDraw* d, u32 nd, u32 last, u32 cull, u32 a0) {
    if (r->ckover || r->nckr >= CK_VREG || r->nckend + nd > CK_VEND ||
        r->nckref + OH_DRAW_WORDS + nd * CK_DRAW_WORDS > s_oh_words) {
        r->ckover = 1;
        return NULL;
    }
    memcpy(&s_ck_rvu, &s_vg, sizeof(VUnif));
    int lv = s_om.lay_valid;
    const void* vs = s_om.v_stream;
    u32 vl = s_om.v_layout, vsc = s_om.v_scales, vc = s_om.v_cull;
    u32* w = r->ckref + r->nckref;
    CkReg* g = (CkReg*)r->ckr + r->nckr;
    *g = (CkReg){a0, r->nckref, nd, r->nckend, 0};
    for (u32 j = 0; j < nd; j++) {
        if (!lv || d[j].stream != vs || d[j].layout != vl) {
            u32 ln;
            const u32* lw = ck_lay(d[j].stream, d[j].layout, &ln);
            if (lw == NULL) {
                s_ckst.vunres++;
                return NULL; /* evicted since the build: this use is not compared */
            }
            memcpy(w, lw, ln * 4);
            w += ln;
            lv = 1;
            vs = d[j].stream;
            vl = d[j].layout;
        }
        if (d[j].scales != vsc) {
            vsh_scales_rows(&s_ck_rvu, d[j].scales);
            vsc = d[j].scales;
        }
        if (cull != vc) {
            w = enc_write(w, GPUREG_FACECULLING_CONFIG, (u32)vsh_cull(cull) & 3);
            vc = cull;
        }
        if ((s_ck_rvu.pend[0] | s_ck_rvu.pend[1] | s_ck_rvu.pend[2]) != 0) {
            w = oh_rows_u(w, s_ck_rvu.pend, &s_ck_rvu);
            s_ck_rvu.pend[0] = s_ck_rvu.pend[1] = s_ck_rvu.pend[2] = 0;
        }
        w = ck_packet(w, d[j].idx, j == nd - 1 ? last : d[j].nidx);
        r->ckend[(g->e + j) * 2 + 1] = (u32)(w - r->ckref);
    }
    r->nckref = (u32)(w - r->ckref);
    r->nckr++;
    r->nckend += nd;
    return g;
}

int plat_gpu_chunk_draw(uint32_t id, uint32_t cull, uint32_t nd, uint32_t last, uint32_t calls) {
    u32 hi = (id & 0xFFFFu) - 1;
    if (s_chunk == 0 || id >> 16 != s_ck.gen || hi >= s_ck.hused) {
        s_ckst.stale++;
        return 0;
    }
    const CkHdr* h = &s_ck.h[hi];
    last = trim3(last);
    const CkDraw* d = s_ck.d + h->d0;
    if (h->cull != cull || nd == 0 || nd > h->nd || last < 3 || last > d[nd - 1].nidx ||
        (h->arena && h->half != s_ma.half)) {
        s_ckst.stale++;
        return 0;
    }
    /* the count word of the packet the last draw is in: the indices of its group up to this member, less what is cut */
    const u32 lastcnt = d[nd - 1].gc - (d[nd - 1].nidx - last);
    const int cut = nd != h->nd || last != d[nd - 1].nidx;
    u32 nw = d[nd - 1].end;
    /* plat_gpu_vsh_drawp's room checks, once for the whole chunk */
    Record* r = oh_rec();
    if (r->used + sizeof(CmdHead) + sizeof(VshDrawP) + 64 > RECORD_BYTES) {
        P2(FLUSH, flush_segment());
    }
    P2(ROOM, oh_need_room(0, nw + PICA_LIST_END_MAX + 4));
    if (!s_last_vconst_valid) {
        return 1;
    }
    s_stats_frame.vsh_calls += calls;
    s_stats_frame.vsh_indices += (nd > 1 ? d[nd - 2].cum : 0) + last;
    s_stats_frame.vsh_draws += nd;
    s_ckst.uses++;
    if (!s_last_state_valid) {
        s_ost.skipped += nd;
        return 1; /* oh_draw: the replay skips a draw before the record's first state */
    }
    /* what oh_draw does before the first draw (for the later draws of a batch it does nothing more) */
    int cls = oh_class(&s_last_state);
    if (cls != OHS_SCENE && s_om.after_scene) {
        oh_mark();
    }
    if (!s_om.vsh_mode) {
        s_om.vsh_mode = 1;
        s_om.c3d = 1;
        s_om.v_stream = NULL;
    }
    if (s_om.c3d) {
        oh_put(CMD_OH_FLUSH, 0);
        s_om.c3d = 0;
        s_ost.flushes++;
    }
    if (s_oh_state_pending || s_om.gpu_valid != 7) {
        int st_;
        P2(OHSTATE, st_ = oh_state_one(&s_last_state));
        if (st_) {
            s_om.v_cull = 0;
        }
        s_oh_state_pending = 0;
    }
    if (!s_om.scissor_empty) {
        r = oh_rec();
        u32 a0 = r->now;
        CkReg* g = s_chunk == 2 ? ck_ref(r, d, nd, last, cull, a0) : NULL;
        int call = s_call && nd == h->nd && last == d[nd - 1].nidx && r->ncall < CK_CALLS;
        u32 wn = nw; /* the words written into the frame list */
        u32 m_lay = h->nlay, m_layw = h->layw, m_fix = h->nfix, m_sc = h->scw, m_cull = 2; /* mapgpu counters: what is sent */
        if (s_ckheld && !call && d[0].scales != s_om.v_scales) {
            /* gxckheld: the first draw's scale rows as oh_draw sends them: only the rows whose values change */
            vsh_scales_rows(&s_vg, d[0].scales);
            s_om.v_scales = d[0].scales;
            for (int k = 0; k < 3; k++) {
                s_ckhst.rows += (u32)__builtin_popcount(s_vg.pend[k] & s_ck.smask[k]);
            }
        }
        oh_ent_flush();
        P2(OHUNIF, oh_unif_flush());
        u32* w = r->ow + r->now;
        if (call) {
            /* gxcall: the whole chunk is called; its words stay where they are (the continuation's size is patched
             * when the run ends, oh_close) */
            u32 at = r->now, sz0, hf = s_ck.half;
            u32 len = pica_enc_call(w, r->owphys + at * 4u, s_ck.phys + h->off * 4u, h->callw * 4u, &sz0);
            r->calls[r->ncall++] = (CkCall){at, len, at + sz0, s_ck.mem + h->off, nw, hf, s_ck.hep[hf]};
            if (g != NULL) {
                g->call = r->ncall;
                for (u32 j = 0; j < nd; j++) {
                    r->ckend[(g->e + j) * 2] = d[j].end; /* in the chunk */
                }
            }
            s_ck.called[hf] = 1;
            s_ck.callp[hf] = plat_gpu_present_count();
            r->now += len;
            r->xcall += nw > len ? nw - len : 0; /* oh_need_room counts the record as copied (ck_put_calls) */
            s_ckst.calls++;
        } else if (s_ckheld) {
            /* gxckheld: the chunk's head (the first draw's layout block, its four scale rows, its cull word) goes out
             * only where oh_draw would send it: the layout when the GPU does not hold this stream and layout, the
             * cull word when the cull mode differs; the scale rows went out above (changed rows only). The rest of
             * the chunk (from the first draw packet) is copied as it is. */
            const u32* src = s_ck.mem + h->off;
            u32 pre = (u32)h->lay_n + h->sc_n + 2u; /* the first draw packet's offset in the chunk */
            u32* p = w;
            if (!s_om.lay_valid || s_om.v_stream != d[0].stream || s_om.v_layout != d[0].layout) {
                u32 pa = s_spgpu && s_om.lay_valid && s_om.v_layout == d[0].layout && d[0].stream != NULL
                             ? osConvertVirtToPhys(d[0].stream)
                             : 0;
                if (pa != 0 && pa >= s_oh_base && ((pa - s_oh_base) & 15u) == 0) {
                    /* spgpu: the same layout on another stream: buffer 0's offset is the one word that differs */
                    p = enc_write(p, GPUREG_ATTRIBBUFFER0_OFFSET, pa - s_oh_base);
                    s_spg.layoff++;
                    s_ckhst.words += h->lay_n - 2u;
                } else {
                    memcpy(p, src, h->lay_n * 4u);
                    p += h->lay_n;
                    s_spg.layblk++;
                }
            } else {
                s_ckhst.lay++;
                s_ckhst.words += h->lay_n;
                m_lay--;
                m_layw -= h->lay_n;
                m_fix -= h->nfix0;
            }
            if (cull != s_om.v_cull) {
                p[0] = src[h->lay_n + h->sc_n];
                p[1] = src[h->lay_n + h->sc_n + 1u];
                p += 2;
            } else {
                s_ckhst.cull++;
                s_ckhst.words += 2;
                m_cull = 0;
            }
            m_sc -= h->sc_n;
            s_ckhst.words += h->sc_n;
            s_ckhst.uses++;
            u32 x = (u32)(p - w); /* the head's words written */
            s_mst.adj += x == 0 && r->now == s_ma_end;
            memcpy(p, src + pre, (nw - pre) * 4u);
            if (cut) {
                p[d[nd - 1].cnt - pre] = lastcnt; /* the batch was called in part */
            }
            if (g != NULL) {
                for (u32 j = 0; j < nd; j++) {
                    r->ckend[(g->e + j) * 2] = r->now + x + d[j].end - pre;
                }
            }
            wn = x + nw - pre;
            r->now += wn;
        } else {
            memcpy(w, s_ck.mem + h->off, nw * 4);
            if (cut) {
                w[d[nd - 1].cnt] = lastcnt; /* the batch was called in part */
            }
            if (g != NULL) {
                for (u32 j = 0; j < nd; j++) {
                    r->ckend[(g->e + j) * 2] = r->now + d[j].end;
                }
            }
            r->now += nw;
            s_ckst.callcopy += s_call != 0;
        }
        s_ma_end = r->now; /* the words of this use end here: the next use that writes nothing before its packet is adjacent */
        s_mst.uses_total++;
        s_mst.uses++;
        s_mst.draws += nd;
        s_mst.idx += (nd > 1 ? d[nd - 2].cum : 0) + last;
        s_mst.lay_blocks += m_lay;
        s_mst.lay_words += m_layw;
        s_mst.fix += m_fix;
        s_mst.scale_words += m_sc;
        s_mst.cull_words += m_cull;
        if (h->arena) {
            s_ma.last_use[h->half] = plat_gpu_present_count();
        }
        s_om.chunk_draws += nd;
        s_ost.draws += nd;
        s_om.lay_valid = 1;
        s_om.v_stream = d[nd - 1].stream;
        s_om.v_layout = d[nd - 1].layout;
        s_om.v_cull = cull;
        /* the rows now as the chunk left them: the last scales, not pending */
        if (!s_fast || d[nd - 1].scales != s_om.v_scales) { /* (equal: the rows are in s_vg already, nothing to set) */
            vsh_scales_rows(&s_vg, d[nd - 1].scales);
            s_om.v_scales = d[nd - 1].scales;
        }
        for (int k = 0; k < 3; k++) {
            s_vg.pend[k] &= ~s_ck.smask[k];
        }
        s_ckst.words += wn;
    }
    s_om.gdraw += nd; /* gpudrawcut/gpudrawskip numbering (gxchunk is off with them) */
    if (cls == OHS_SCENE) {
        oh_stereo_after(cls, 0);
    } else if (cls == OHS_LAYER) {
        r = oh_rec();
        r->oh_tail_draws += nd;
        r->oh_tail_z += s_last_state.depth_write ? nd : 0;
    }
    s_om.packet = NULL;
    s_last_vdraw = NULL;
    s_ckst.draws += nd;
    return 1;
}

/* ---- switch gximmfl: immediate draws straight into the frame list (GX native step 4, docs/PORT_3DS_GX_NATIVE.md) ----
 * Needs gxchunk (so gxone=1, gxonehop=1, gxthread=0: the game thread writes the frame list). plat_gpu_imm_begin
 * gives the front end the place in the record's index arena for the draw's indices (it writes them there: nothing is
 * copied), after the light and uniform block (sent when their ids changed, as plat_gpu_vsh_light/const) and
 * plat_gpu_vsh_draw's room checks; plat_gpu_imm_end writes the draw as oh_draw writes a shader draw (stereo mark,
 * flush, the class blocks whose ids the GPU does not hold, the layout block, the cull word, the pending uniform rows,
 * the packet; or the merge into the last packet). The index address comes from the arena's physical base taken once
 * per record (linear memory is physically contiguous), not osConvertVirtToPhys per draw.
 * gximmfl=2: before the draw's words, the words the old path (plat_gpu_vsh_draw's oh_draw) writes from there are
 * built from the old inputs into the record's ckref (as gxchunk=2's, whose buffers and ck_verify it shares); a merge
 * patches the old packet's count too. When the record comes back both streams go through pica_model, compared at
 * every immediate draw ("gximmfl frame" line: draws, merged; verify draws, differ). */
static struct {
    u32 draws, merged, none;
    u32 fchecks, froute, fidx; /* the front end's totals (plat_gpu_immfl_note) */
} s_imst;
static u32 s_im_pa[2];   /* physical address of each record's index arena (0: not taken yet) */
static u32* s_imv_pkt;   /* gximmfl=2: the last packet written by plat_gpu_imm_end ... */
static u32 s_imv_cnt;    /* ... and the offset of its count word in the record's ckref (~0: none) */

int plat_gpu_immfl_active(void) { return s_immfl; }

void plat_gpu_immfl_note(uint32_t checks, uint32_t route_differ, uint32_t idx_differ) {
    s_imst.fchecks = checks;
    s_imst.froute = route_differ;
    s_imst.fidx = idx_differ;
}

uint16_t* plat_gpu_imm_begin(const PlatGpuVshConst* c, uint32_t cid, const PlatGpuVshLight* l, uint32_t lid,
                             uint32_t layout, uint32_t nidx) {
    if (l != NULL) {
        plat_gpu_vsh_light(l, lid);
    }
    plat_gpu_vsh_const(c, cid);
    /* plat_gpu_vsh_draw's checks, in its order */
    if (nidx < 3 || nidx > INDEX_ARENA || PLAT_VSH_STRIDE(layout) == 0) {
        s_imst.none++;
        return NULL;
    }
    Record* r = &s_rec[s_cur];
    if (r->nidx + nidx > INDEX_ARENA || r->used + sizeof(CmdHead) + sizeof(VshDraw) + 64 > RECORD_BYTES) {
        P2(FLUSH, flush_segment());
    }
    P2(ROOM, oh_need_room(0, 0));
    if (!s_last_vconst_valid) {
        s_imst.none++;
        return NULL;
    }
    r = &s_rec[s_cur];
    return r->idx + r->nidx;
}

/* gximmfl=2: the words oh_draw writes for this draw from here (s_om and s_vg as they are, after the layout block),
 * into the record's ckref: the scale rows when the scales changed, the cull word when it changed, the pending rows,
 * the packet (index address by osConvertVirtToPhys). The region; NULL: not compared. */
static CkReg* imv_ref(Record* r, u32 scales, u32 cull, const u16* idx, u32 count, u32 a0) {
    s_imv_cnt = ~0u;
    if (r->ckover || r->nckr >= CK_VREG || r->nckend + 1 > CK_VEND ||
        r->nckref + OH_DRAW_WORDS + CK_DRAW_WORDS > s_oh_words) {
        r->ckover = 1;
        return NULL;
    }
    memcpy(&s_ck_rvu, &s_vg, sizeof(VUnif));
    u32* w = r->ckref + r->nckref;
    CkReg* g = (CkReg*)r->ckr + r->nckr;
    *g = (CkReg){a0, r->nckref, 1, r->nckend, 0};
    if (scales != s_om.v_scales) {
        vsh_scales_rows(&s_ck_rvu, scales);
    }
    if (cull != s_om.v_cull) {
        w = enc_write(w, GPUREG_FACECULLING_CONFIG, (u32)vsh_cull(cull) & 3);
    }
    if ((s_ck_rvu.pend[0] | s_ck_rvu.pend[1] | s_ck_rvu.pend[2]) != 0) {
        w = oh_rows_u(w, s_ck_rvu.pend, &s_ck_rvu);
    }
    s_imv_cnt = (u32)(w - r->ckref) + s_tpl_cnt;
    w = ck_packet(w, idx, count);
    r->ckend[g->e * 2] = a0; /* the new stream's end: set by the caller */
    r->ckend[g->e * 2 + 1] = (u32)(w - r->ckref);
    r->nckref = (u32)(w - r->ckref);
    r->nckr++;
    r->nckend++;
    return g;
}

void plat_gpu_imm_end(const void* stream, uint32_t layout, uint32_t scales, uint32_t cull, uint32_t nidx) {
    Record* r = &s_rec[s_cur];
    u32 first = r->nidx;
    const u16* idx = r->idx + first;
    r->nidx += nidx;
    s_stats_frame.vsh_calls++;
    s_stats_frame.vsh_indices += nidx;
    /* plat_gpu_vsh_draw's merge test (gxonehop=1), on what the words hold */
    VshDraw* l = s_last_vdraw;
    if (s_merge && l != NULL && l->stream == stream && l->layout == layout && l->scales == scales && l->cull == cull &&
        s_oh_idx_end == idx) { /* D2: the end is an address (arena or a stream's linear index segment) */
        if (!s_last_state_valid) {
            s_ost.skipped++;
            return;
        }
        if (s_om.packet != NULL) {
            s_om.packet[s_tpl_cnt] += nidx;
            if (s_immfl == 2 && s_om.packet == s_imv_pkt && s_imv_cnt != ~0u) {
                r->ckref[s_imv_cnt] += nidx; /* the old path merges the same way */
            }
        }
        s_oh_idx_end += nidx;
        s_ost.merged++;
        s_imst.merged++;
        return;
    }
    s_stats_frame.vsh_draws++;
    if (!s_last_state_valid) {
        s_ost.skipped++;
        return; /* the replay skips a draw before the record's first state */
    }
    /* oh_draw, a draw from the index arena (drawp 0) */
    int cls = oh_class(&s_last_state);
    if (cls != OHS_SCENE && s_om.after_scene) {
        oh_mark();
    }
    if (!s_om.vsh_mode) {
        s_om.vsh_mode = 1;
        s_om.c3d = 1;
        s_om.v_stream = NULL;
    }
    if (s_om.c3d) {
        oh_put(CMD_OH_FLUSH, 0);
        s_om.c3d = 0;
        s_ost.flushes++;
    }
    if (s_oh_state_pending || s_om.gpu_valid != 7) {
        int st_;
        P2(OHSTATE, st_ = oh_state_one(&s_last_state));
        if (st_) {
            s_om.v_cull = 0;
        }
        s_oh_state_pending = 0;
    }
    u32* packet = NULL;
    if (!s_om.scissor_empty) {
        if (!s_om.lay_valid || stream != s_om.v_stream || layout != s_om.v_layout) {
            P2(OHLAY, oh_lay(stream, layout));
            s_om.lay_valid = 1;
            s_om.v_stream = stream;
            s_om.v_layout = layout;
        }
        r = oh_rec();
        CkReg* g = s_immfl == 2 ? imv_ref(r, scales, cull, idx, nidx, r->now) : NULL;
        if (scales != s_om.v_scales) {
            vsh_scales_rows(&s_vg, scales);
            s_om.v_scales = scales;
        }
        u32* w = r->ow + r->now;
        if (cull != s_om.v_cull) {
            w = enc_write(w, GPUREG_FACECULLING_CONFIG, (u32)vsh_cull(cull) & 3);
            s_om.v_cull = cull;
        }
        if (s_om.ent_want >= 0 && s_om.ent_want != s_om.ent_gpu) {
            w = enc_write(w, GPUREG_VSH_ENTRYPOINT, 0x7FFF0000u | s_ent_off[s_om.ent_want]);
            s_om.ent_gpu = s_om.ent_want;
            s_ost.entw++;
        }
        if ((s_vg.pend[0] | s_vg.pend[1] | s_vg.pend[2]) != 0) {
            P2(OHROWS, w = oh_rows(w, s_vg.pend));
            s_vg.pend[0] = s_vg.pend[1] = s_vg.pend[2] = 0;
        }
        u32 ai = (u32)(r - s_rec) & 1u;
        if (s_im_pa[ai] == 0) {
            /* linear memory, VRAM and QTM are mapped physically contiguous (at 0x14000000 and above); the heap is
             * not: there (place=) the address is converted per draw (1 marks it) */
            s_im_pa[ai] = (uintptr_t)r->idx >= 0x14000000u ? osConvertVirtToPhys(r->idx) : 1u;
        }
        u32 pa;
        P2(VIRT, pa = s_im_pa[ai] != 1u ? s_im_pa[ai] + first * 2u : osConvertVirtToPhys(idx));
        if (pa >= s_oh_base && plat_gpudump_draw_filter(s_frame_counter, s_om.seq, s_om.gdraw++)) {
            packet = w;
            memcpy(packet, s_tpl, s_tpl_n * 4);
            packet[s_tpl_idx] = (pa - s_oh_base) | (u32)C3D_UNSIGNED_SHORT << 31;
            packet[s_tpl_cnt] = nidx;
            w += s_tpl_n;
            s_om.chunk_draws++;
            s_ost.draws++;
        }
        r->now = (u32)(w - r->ow);
        if (g != NULL) {
            r->ckend[g->e * 2] = r->now;
        }
    }
    P2(OHSTEREO, oh_stereo_after(cls, s_last_state.depth_write));
    s_om.packet = packet;
    s_imv_pkt = packet;
    s_oh_md = (VshDraw){stream, layout, scales, cull, 0, 0};
    s_last_vdraw = &s_oh_md;
    s_oh_idx_end = idx + nidx;
    s_imst.draws++;
}

/* Render thread: a run of words as a command list of its own (1), or 0 when the GX queue has no room for it (the
 * caller copies the words into citro3d's buffer). citro3d's words since its last split go first. */
static int ck_submit(const OhWords* c) {
    /* the queue holds 32 and runs only at C3D_FrameEnd: 20 for the lists, the rest for the strip copies (which start
     * a new frame past 24), the frame's last split, the present and the stereo transfers */
    if (s_gx_entries + 2 > 20) {
        s_ckst.subcopy++;
        return 0;
    }
    if (gpuCmdBufOffset != 0) {
        u16 nb = ((const gxCmdQueue_s*)(const void*)__C3D_Context)->numEntries;
        C3D_FrameSplit(0);
        s_gx_entries++;
        s_ckst.splits++;
        hangloc_split_note(nb);
    }
    GX_ProcessCommandList((u32*)c->w, (c->n + c->tail) * 4u, 0);
    hangloc_list_note(c->w, c->n + c->tail);
    s_gx_entries++;
    s_ckst.subs++;
    return 1;
}

/* gxcall, render thread: a run that cannot be submitted is copied into citro3d's buffer with each call replaced by
 * the words a copy writes (the chunk without its return): the register sequence of gxcall=0. */
static void ck_put_calls(const Record* r, const OhWords* c) {
    const u32* p = c->w;
    for (u32 i = c->c0; i < c->c0 + c->nc; i++) {
        const CkCall* k = &r->calls[i];
        cmd_put(p, (u32)(r->ow + k->at - p));
        cmd_put(k->cw, k->cn);
        p = r->ow + k->at + k->len;
    }
    cmd_put(p, (u32)(c->w + c->n - p));
    s_ckst.ccopy += c->nc;
}

static void ck_feed2(const u32* w, u32 n) {
    pica_model_feed(s_ck_ma, w, n);
    pica_model_feed(s_ck_mb, w, n);
}

/* gxstereo=4, game thread, when the record comes back (its captures filled): the tail start built at the record's end
 * through the register model, against
 *  A: the words the GPU got from the record's start to the last mark (marks' own words not applied, as the replay does),
 *     where both know a register: the start must hold what the stream had set;
 *  C: the old mark's words and the old tail up to its first draw packet (what the old path sends there), where both
 *     know: the start must hold the same values; and the registers C knows and the start does not (only when the
 *     start held blocks and a layout), minus the draw packet's own: the draw writes those itself in the new path
 *     (the cull word and the scale rows when they changed), the log lists them. */
static struct {
    u32 checks, a_differ, c_differ, unres, partial, unc_rows, unc_fog, logged;
    u32 unc[PICA_NREG / 32 + 1];
} s_stv;
static u32 pica_cmd_len(const u32* w) { return ((w[1] >> 20 & 0x7FFu) + 3u) & ~1u; }
static void st_feed_cap(PicaModel* m, const OhCap* b) {
    const OhCap* src = b->ref != NULL && b->ref->n > 0 ? b->ref : b;
    if (src->n > 0) {
        pica_model_feed(m, src->res, src->n);
    } else {
        pica_model_reset(m);
    }
}
static void st_verify(Record* r) {
    if (r->tv_w == NULL || r->tv_off < 0) {
        return;
    }
    s_stv.checks++;
    PicaModel *a = s_tv_a, *b = s_tv_b, *c = s_tv_c;
    pica_model_reset(a);
    pica_model_reset(b);
    pica_model_reset(c);
    u8* last = r->data + r->tv_off;
    for (u8* p = r->data; p < last;) {
        CmdHead* hd = (CmdHead*)p;
        u8* body = p + sizeof(CmdHead);
        p = body + hd->size;
        switch (hd->type) {
        case CMD_OH_CAPTURE: st_feed_cap(a, (const OhCap*)body); break;
        case CMD_OH_WORDS: pica_model_feed(a, ((const OhWords*)body)->w, ((const OhWords*)body)->n); break;
        case CMD_OH_MARK:
        case CMD_OH_UNIF:
        case CMD_STATE:
        case CMD_STATE_DELTA:
        case CMD_FOG:
        case CMD_VSH_CONST:
        case CMD_VSH_LIGHT: break;
        default: pica_model_reset(a); break; /* citro3d writes registers the model does not see */
        }
    }
    pica_model_feed(b, r->tv_w, r->tv_n1);
    pica_model_feed(b, r->tv_w + r->tv_n1, r->tv_n - r->tv_n1);
    int lay_ok = 1;
    if (r->tv_lay != NULL) {
        const OhCap* l = (const OhCap*)r->tv_lay;
        const OhCap* src = l->ref != NULL && l->ref->n > 0 ? l->ref : l;
        if (src->n > 0) {
            pica_model_feed(b, src->res, src->n);
        } else {
            lay_ok = 0;
            s_stv.unres++;
        }
    }
    PicaModelDiff d;
    pica_model_cmp(a, b, &d);
    s_stv.a_differ += d.differ != 0;
    if (d.differ != 0 && s_stv.logged < 16) {
        s_stv.logged++;
        PLOG_W("gxstereo=4 verify: frame %lu, tail start against the stream: %lu differ, first %04lx: stream %08lx, start %08lx",
               (unsigned long)r->frame, (unsigned long)d.differ, (unsigned long)d.first_reg, (unsigned long)d.first_a,
               (unsigned long)d.first_b);
    }
    /* C: the old mark and the old tail up to the first draw packet */
    const OhMark* m = (const OhMark*)(last + sizeof(CmdHead));
    pica_model_feed(c, m->w, m->n);
    int stop = 0;
    for (u8* p = last + sizeof(CmdHead) + ((CmdHead*)last)->size; p < r->data + r->used && !stop;) {
        CmdHead* hd = (CmdHead*)p;
        u8* body = p + sizeof(CmdHead);
        p = body + hd->size;
        if (hd->type == CMD_OH_CAPTURE) {
            const OhCap* cp = (const OhCap*)body;
            const OhCap* src = cp->ref != NULL && cp->ref->n > 0 ? cp->ref : cp;
            if (src->n > 0) {
                pica_model_feed(c, src->res, src->n);
            } else {
                stop = 1;
            }
        } else if (hd->type == CMD_OH_WORDS) {
            const OhWords* ow = (const OhWords*)body;
            for (u32 o = 0; o < ow->n;) {
                u32 reg = ow->w[o + 1] & 0xFFFFu, len = pica_cmd_len(ow->w + o);
                if (reg == GPUREG_DRAWARRAYS || reg == GPUREG_DRAWELEMENTS) {
                    stop = 1;
                    break;
                }
                pica_model_feed(c, ow->w + o, len);
                o += len;
            }
        } else if (hd->type != CMD_OH_FLUSH && hd->type != CMD_OH_UNIF && hd->type != CMD_STATE &&
                   hd->type != CMD_STATE_DELTA && hd->type != CMD_FOG && hd->type != CMD_VSH_CONST &&
                   hd->type != CMD_VSH_LIGHT) {
            stop = 1;
        }
    }
    pica_model_cmp(c, b, &d);
    s_stv.c_differ += d.differ != 0;
    if (d.differ != 0 && s_stv.logged < 16) {
        s_stv.logged++;
        PLOG_W("gxstereo=4 verify: frame %lu, tail start against the old mark path: %lu differ, first %04lx: old %08lx, "
               "start %08lx",
               (unsigned long)r->frame, (unsigned long)d.differ, (unsigned long)d.first_reg, (unsigned long)d.first_a,
               (unsigned long)d.first_b);
    }
    if (!r->tv_full || !lay_ok) {
        s_stv.partial++; /* the tail resends the blocks or the layout itself: nothing to cover */
        return;
    }
    u8 pkt[PICA_NREG] = {0}; /* the draw packet's registers */
    for (u32 o = 0; o + 1 < s_tpl_n;) {
        u32 reg = s_tpl[o + 1] & 0xFFFFu, n = (s_tpl[o + 1] >> 20 & 0x7FFu) + 1u;
        for (u32 k = 0; k < n && reg + k < PICA_NREG; k++) {
            pkt[reg + k] = 1;
        }
        o += pica_cmd_len(s_tpl + o);
    }
    for (u32 i = 0; i < PICA_NREG; i++) {
        if (c->known[i] && !b->known[i] && !pkt[i]) {
            s_stv.unc[i >> 5] |= 1u << (i & 31);
        }
    }
    for (u32 i = 0; i < 96; i++) {
        s_stv.unc_rows += c->unif_known[i] && !b->unif_known[i];
    }
    for (u32 i = 0; i < 128; i++) {
        s_stv.unc_fog += c->fog_known[i] && !b->fog_known[i];
    }
}
static void st_verify_log(void) {
    char list[160];
    u32 n = 0, pos = 0;
    list[0] = 0;
    for (u32 i = 0; i < PICA_NREG; i++) {
        if (s_stv.unc[i >> 5] >> (i & 31) & 1) {
            n++;
            if (pos < sizeof(list) - 8) {
                pos += (u32)snprintf(list + pos, sizeof(list) - pos, " %03lx", (unsigned long)i);
            }
        }
    }
    PLOG_I("gxstereo=4 verify: %lu tail starts checked, differing from the stream %lu, from the old mark path %lu, layout "
           "words unresolved %lu, starts without blocks or layout %lu; registers the old path sends and the start does "
           "not (the draw writes them itself) %lu:%s; rows %lu, fog entries %lu",
           (unsigned long)s_stv.checks, (unsigned long)s_stv.a_differ, (unsigned long)s_stv.c_differ,
           (unsigned long)s_stv.unres, (unsigned long)s_stv.partial, (unsigned long)n, list, (unsigned long)s_stv.unc_rows,
           (unsigned long)s_stv.unc_fog);
    u32 lg = s_stv.logged;
    memset(&s_stv, 0, sizeof(s_stv));
    s_stv.logged = lg;
}

/* gxcall=2: the call's words as the command processor reads them (pica_call_parse): the chunk at ADDR1 with SIZE1, a
 * return at its end (pica_ret_check), the continuation at ADDR0 right after the call, 16-byte aligned, with SIZE0 to
 * the end of the run (run_end, words in ow). The chunk's words; NULL (logged) when anything differs. */
static const u32* ck_call_resolve(const Record* r, const CkCall* k, u32 run_end) {
    PicaCall pc;
    u32 n = pica_call_parse(r->ow + k->at, k->len, &pc);
    u32 body = (k->cn + 3u) & ~3u, cbytes = (body + PICA_RET_WORDS) * 4u;
    u32 ret = r->owphys + (k->at + k->len) * 4u, cphys = osConvertVirtToPhys(k->cw);
    const char* why = NULL;
    if (n != k->len || pc.set != 0xFu) {
        why = "not a call";
    } else if (pc.addr[1] << 3 != cphys || (cphys & 15u) != 0) {
        why = "chunk address";
    } else if (pc.size[1] << 3 != cbytes || !pica_ret_check(k->cw + k->cn, body + PICA_RET_WORDS - k->cn)) {
        why = "chunk size or return";
    } else if (pc.addr[0] << 3 != ret || (ret & 15u) != 0) {
        why = "continuation address";
    } else if (pc.size[0] << 3 != (run_end - (k->at + k->len)) * 4u || ((run_end - (k->at + k->len)) & 3u) != 0) {
        why = "continuation size";
    }
    if (why == NULL) {
        return k->cw;
    }
    if (s_ckst.logged < 16) {
        s_ckst.logged++;
        PLOG_W("gxcall verify: frame %lu, call at word %lu: %s (size0 %lx addr0 %lx size1 %lx addr1 %lx; chunk %lx, %lu "
               "bytes; continuation %lx, %lu words)",
               (unsigned long)r->frame, (unsigned long)k->at, why, (unsigned long)pc.size[0], (unsigned long)pc.addr[0],
               (unsigned long)pc.size[1], (unsigned long)pc.addr[1], (unsigned long)cphys, (unsigned long)cbytes,
               (unsigned long)ret, (unsigned long)(run_end - (k->at + k->len)));
    }
    return NULL;
}

/* gxchunk=2, game thread, when the record comes back (its captures filled): both word streams through the model. */
static void ck_verify(Record* r) {
    if (r->ckover) {
        s_ckst.vover++;
        return;
    }
    if (r->nckr == 0) {
        return;
    }
    pica_model_reset(s_ck_ma);
    pica_model_reset(s_ck_mb);
    const CkReg* g = r->ckr;
    u32 ri = 0;
    for (u8* p = r->data; p < r->data + r->used;) {
        CmdHead* hd = (CmdHead*)p;
        u8* body = p + sizeof(CmdHead);
        p = body + hd->size;
        if (hd->type == CMD_OH_CAPTURE) {
            const OhCap* b = (const OhCap*)body;
            const OhCap* src = b->ref != NULL && b->ref->n > 0 ? b->ref : b;
            if (src->n > 0) {
                ck_feed2(src->res, src->n);
            } else {
                pica_model_reset(s_ck_ma); /* words the model did not see: both start again */
                pica_model_reset(s_ck_mb);
            }
            continue;
        }
        if (hd->type == CMD_OH_MARK) {
            continue; /* mono: its words are not applied */
        }
        if (hd->type != CMD_OH_WORDS) {
            /* citro3d writes registers here (its flush, setters, a clear, copy or CPU-path draw) that the model does
             * not see: both start again (after it both word streams send every block again) */
            pica_model_reset(s_ck_ma);
            pica_model_reset(s_ck_mb);
            continue;
        }
        const OhWords* c = (const OhWords*)body;
        u32 o = (u32)(c->w - r->ow), end = o + c->n;
        while (o < end) {
            while (ri < r->nckr && g[ri].a0 < o) {
                ri++;
                s_ckst.vunres++; /* a region of words the record did not keep */
            }
            if (ri < r->nckr && g[ri].a0 == o) {
                const u32* ends = r->ckend + g[ri].e * 2;
                u32 b = g[ri].b0;
                const CkCall* k = g[ri].call != 0 ? &r->calls[g[ri].call - 1] : NULL;
                const u32* cw = NULL; /* gxcall: the chunk the call's words name (the GPU's path, expanded) */
                if (k != NULL) {
                    u32 run_end = (u32)(c->w - r->ow) + c->n + c->tail;
                    if (s_ck.hep[k->half] != k->hep) {
                        s_ckst.vunres++; /* the store half started again since: its words are gone */
                        pica_model_reset(s_ck_ma);
                        pica_model_reset(s_ck_mb);
                        o = k->at + k->len;
                        ri++;
                        continue;
                    }
                    cw = ck_call_resolve(r, k, run_end);
                    s_ckst.vcalls++;
                    if (cw == NULL) {
                        s_ckst.vcbad++;
                        pica_model_reset(s_ck_ma);
                        pica_model_reset(s_ck_mb);
                        o = k->at + k->len;
                        ri++;
                        continue;
                    }
                    pica_model_feed(s_ck_ma, r->ow + o, k->at - o); /* the pending rows before the call */
                    o = 0;
                }
                for (u32 j = 0; j < g[ri].nd; j++) {
                    pica_model_feed(s_ck_ma, (cw != NULL ? cw : r->ow) + o, ends[2 * j] - o);
                    pica_model_feed(s_ck_mb, r->ckref + b, ends[2 * j + 1] - b);
                    o = ends[2 * j];
                    b = ends[2 * j + 1];
                    PicaModelDiff df;
                    pica_model_cmp(s_ck_ma, s_ck_mb, &df);
                    s_ckst.vchecks++;
                    s_ckst.vone += df.one_sided;
                    if (df.differ != 0) {
                        s_ckst.vdiffer++;
                        if (s_ckst.logged < 16) {
                            s_ckst.logged++;
                            PLOG_W("gxchunk verify: frame %lu, chunk draw %lu of %lu: %lu differ, first %04lx: chunk "
                                   "%08lx, per draw %08lx",
                                   (unsigned long)r->frame, (unsigned long)j, (unsigned long)g[ri].nd,
                                   (unsigned long)df.differ, (unsigned long)df.first_reg, (unsigned long)df.first_a,
                                   (unsigned long)df.first_b);
                        }
                    }
                    if (s_ck_ma->draws != s_ck_mb->draws && s_ckst.logged < 16) {
                        s_ckst.logged++;
                        PLOG_W("gxchunk verify: frame %lu, draw counts differ (%lu, %lu)", (unsigned long)r->frame,
                               (unsigned long)s_ck_ma->draws, (unsigned long)s_ck_mb->draws);
                    }
                }
                if (k != NULL) {
                    o = k->at + k->len; /* the continuation */
                }
                ri++;
                continue;
            }
            u32 nx = ri < r->nckr && g[ri].a0 < end ? g[ri].a0 : end;
            ck_feed2(r->ow + o, nx - o);
            o = nx;
        }
    }
    s_ckst.vunres += r->nckr - ri;
}

static void ck_log(u32 f) {
    PLOG_I("gxchunk frame %lu: per frame chunk uses %lu (draws %lu, words %lu), built %lu, not yet %lu, never %lu, "
           "stale %lu; store resets %lu (%lu of %lu words, %lu chunks)",
           (unsigned long)s_frame_counter, (unsigned long)(s_ckst.uses / f), (unsigned long)(s_ckst.draws / f),
           (unsigned long)(s_ckst.words / f), (unsigned long)(s_ckst.built / f), (unsigned long)(s_ckst.notnow / f),
           (unsigned long)(s_ckst.never / f), (unsigned long)(s_ckst.stale / f), (unsigned long)s_ckst.resets,
           (unsigned long)s_ck.used, (unsigned long)s_ck.cap, (unsigned long)s_ck.hused);
    PLOG_I("gxchunk frame %lu: lists submitted %lu, citro3d splits %lu, copied %lu; verify draws %lu differ %lu "
           "one-sided %lu not compared %lu records over %lu",
           (unsigned long)s_frame_counter, (unsigned long)(s_ckst.subs / f), (unsigned long)(s_ckst.splits / f),
           (unsigned long)(s_ckst.subcopy / f), (unsigned long)s_ckst.vchecks, (unsigned long)s_ckst.vdiffer,
           (unsigned long)s_ckst.vone, (unsigned long)s_ckst.vunres, (unsigned long)s_ckst.vover);
    if (s_ma_wanted) {
        PLOG_I("mapgpu frame %lu: per frame chunk uses %lu, draws %lu, indices %lu; sent: layout blocks %lu (%lu words, %lu fixed "
               "attribute sets), scale-row words %lu, cull words %lu",
               (unsigned long)s_frame_counter, (unsigned long)(s_mst.uses / f), (unsigned long)(s_mst.draws / f),
               (unsigned long)(s_mst.idx / f), (unsigned long)(s_mst.lay_blocks / f), (unsigned long)(s_mst.lay_words / f),
               (unsigned long)(s_mst.fix / f), (unsigned long)(s_mst.scale_words / f), (unsigned long)(s_mst.cull_words / f));
        PLOG_I("mapgpu store: %lu chunks, %lu draws (packets), %lu indices, %lu vertices (index ranges; in linear %lu, VRAM %lu, "
               "QTM %lu); u16 indices; merged draws %lu; arena %s %lu of %lu KB (half %lu, chunks built in it %lu), full %lu, "
               "no layout yet %lu, waits %lu",
               (unsigned long)s_ck.hused, (unsigned long)s_mst.cdraws, (unsigned long)s_mst.cidx, (unsigned long)s_mst.cverts,
               (unsigned long)s_mst.creg[0], (unsigned long)s_mst.creg[1], (unsigned long)s_mst.creg[2],
               (unsigned long)s_mst.merged, s_ma.on ? s_ma.tier : "off", (unsigned long)(s_ma.used >> 10),
               (unsigned long)(s_ma.cap >> 10), (unsigned long)s_ma.half, (unsigned long)s_mst.arena_chunks,
               (unsigned long)s_mst.full, (unsigned long)s_mst.nolay, (unsigned long)s_mst.waits);
        PLOG_I("mapgpu copies: patch fails %lu, copied vertices %lu indices %lu, verify %lu checks %lu bad; chunk uses with no word "
               "written since the last packet (merge candidates) %lu of %lu",
               (unsigned long)s_mst.patchfail, (unsigned long)s_mst.copied_v, (unsigned long)s_mst.copied_i,
               (unsigned long)s_mst.vcheck, (unsigned long)s_mst.vbad, (unsigned long)s_mst.adj, (unsigned long)s_mst.uses_total);
        for (u32 i = 0; i < s_mst.lay_hist_cnt && i < 8; i++) {
            u32 l = s_mst.lay_hist[i];
            PLOG_I("mapgpu layout %08lx: stride %lu, position %s, slots %lu, normal %lu: %lu draws, %lu indices, %lu vertices in the store",
                   (unsigned long)l, (unsigned long)PLAT_VSH_STRIDE(l), (l & PLAT_VSH_POS_S16) ? "s16" : "f32",
                   (unsigned long)PLAT_VSH_NSLOTS(l), (unsigned long)((l & PLAT_VSH_NRM) ? 1 : 0),
                   (unsigned long)s_mst.lay_hist_d[i], (unsigned long)s_mst.lay_hist_n[i], (unsigned long)s_mst.lay_hist_v[i]);
        }
        s_mst.uses = s_mst.draws = s_mst.idx = s_mst.lay_blocks = s_mst.lay_words = s_mst.fix = s_mst.scale_words = s_mst.cull_words = 0;
    }
    if (s_ckheld) {
        PLOG_I("gxckheld frame %lu: per frame chunk uses %lu, layout blocks held %lu, cull words held %lu, scale rows "
               "sent %lu, head words not sent %lu (scale rows counted whole)",
               (unsigned long)s_frame_counter, (unsigned long)(s_ckhst.uses / f), (unsigned long)(s_ckhst.lay / f),
               (unsigned long)(s_ckhst.cull / f), (unsigned long)(s_ckhst.rows / f), (unsigned long)(s_ckhst.words / f));
        memset(&s_ckhst, 0, sizeof(s_ckhst));
    }
    if (s_call) {
        PLOG_I("gxcall frame %lu: per frame calls %lu, copied uses %lu, calls copied by the render thread %lu; store "
               "waits %lu, half %lu; verify calls %lu bad %lu (counts since the last line)",
               (unsigned long)s_frame_counter, (unsigned long)(s_ckst.calls / f), (unsigned long)(s_ckst.callcopy / f),
               (unsigned long)(s_ckst.ccopy / f), (unsigned long)s_ckst.waits, (unsigned long)s_ck.half,
               (unsigned long)s_ckst.vcalls, (unsigned long)s_ckst.vcbad);
    }
    if (s_immfl) {
        /* with gxchunk=1 the verify counts of the line above are the immediate draws' alone */
        PLOG_I("gximmfl frame %lu: per frame draws %lu merged %lu none %lu; front-end checks %lu route differ %lu "
               "index differ %lu (total)",
               (unsigned long)s_frame_counter, (unsigned long)(s_imst.draws / f), (unsigned long)(s_imst.merged / f),
               (unsigned long)(s_imst.none / f), (unsigned long)s_imst.fchecks, (unsigned long)s_imst.froute,
               (unsigned long)s_imst.fidx);
        s_imst.draws = s_imst.merged = s_imst.none = 0;
    }
    u32 logged = s_ckst.logged;
    memset(&s_ckst, 0, sizeof(s_ckst)); /* the render thread's counters: racy, for the log only */
    s_ckst.logged = logged;
}

/* 1 in an emulator (as calib_mode.c): its GPU cannot read QTM */
static int gpu_on_emulator(void) {
    s64 v = 0, lv = -1;
    int citra = R_SUCCEEDED(svcGetSystemInfo(&v, 0x20000, 0)) && v == 1;
    int lq = R_SUCCEEDED(svcGetSystemInfo(&lv, 0x10000, 0));
    return citra || (lq && lv == 0);
}

/* Start-up, after oh_init (the frame list): the chunk store, the scale rows, gxchunk=2's buffers. */
static int ck_init(void) {
    /* gxcall: two halves, each the size gxchunk=1 needs (gor_01, pik_00: 54 000-62 600 of 65 536 words) */
    u32 kdef = s_call ? 512u : 256u;
    u32 kb = (u32)plat_switch_int("gxchunkkb", (int)kdef);
    if (kb < 64 || kb > 2048) {
        kb = kdef;
    }
    int h = plat_place_register("gx chunks", kb << 10, 16, PLAT_PREFS(PLAT_TIER_LINEAR, PLAT_TIER_HEAP),
                                PLAT_PF_GPU_READ);
    const char* tier = "none";
    s_ck.mem = h >= 0 ? plat_place_alloc(h, kb << 10, 16) : NULL;
    if (h >= 0) {
        plat_place_info(h, NULL, NULL, NULL, &tier);
    }
    s_ck.cap = kb << 8;
    s_ck.hcap = 2048;
    s_ck.dcap = 4096;
    s_ck.h = malloc(s_ck.hcap * sizeof(CkHdr));
    s_ck.d = malloc(s_ck.dcap * sizeof(CkDraw));
    s_ck.gen = 1;
    if (s_ck.mem == NULL || s_ck.h == NULL || s_ck.d == NULL) {
        PLOG_W("gxchunk: no memory for the chunk store: off");
        return 0;
    }
    s_ck.mem0 = s_ck.mem;
    if (s_call) {
        /* the GPU reads the chunks and the frame list's calls: both in linear memory (physically contiguous, flushed
         * by C3D_FrameEnd(0)) */
        for (int i = 0; i < 2 && s_call; i++) {
            s_rec[i].calls = malloc(CK_CALLS * sizeof(CkCall));
            s_rec[i].owphys = osConvertVirtToPhys(s_rec[i].ow);
            if (s_rec[i].calls == NULL || s_rec[i].owphys == 0 || (s_rec[i].owphys & 15u) != 0) {
                s_call = 0;
            }
        }
        if (!s_call || strcmp(tier, "LINEAR") != 0 || !s_ck_tier_linear) {
            PLOG_W("gxcall: off (it needs the chunk store and the frame list in linear memory: %s, %s)", tier,
                   s_ck_tier_linear ? "LINEAR" : "not linear");
            s_call = 0;
        } else {
            s_ck.cap >>= 1; /* two halves */
            s_ck.phys = osConvertVirtToPhys(s_ck.mem);
        }
    }
    if (s_ma_wanted) {
        /* mapgpu: the arena (two halves), QTM on the console when the boot reservation (memplace.c) found room */
        int tsw = plat_switch_int("mapgputier", 0); /* 0 auto (QTM, then linear), 1 linear, 2 QTM (then linear) */
        int emu = gpu_on_emulator();
        int ql = tsw != 1 && !emu;
        int kbm = plat_switch_int("mapgpukb", ql ? 256 : 1536);
        if (kbm < 64 || kbm > 4096) {
            kbm = ql ? 256 : 1536;
        }
        u32 half = (u32)kbm << 10;
        int ah = plat_place_register("map arena", 2u * half, 16, ql ? PLAT_PREFS(PLAT_TIER_QTM, PLAT_TIER_LINEAR) : PLAT_PREFS(PLAT_TIER_LINEAR),
                                     PLAT_PF_GPU_READ);
        u8* base = ah >= 0 ? plat_place_alloc(ah, 2u * half, 16) : NULL;
        const char* atier = "none";
        if (ah >= 0) {
            plat_place_info(ah, NULL, NULL, NULL, &atier);
        }
        if (base == NULL || (strcmp(atier, "LINEAR") != 0 && strcmp(atier, "QTM") != 0)) {
            PLOG_W("mapgpu: no memory for the map arena (%s): chunks stay on the streams, the layout and cull words are still held", atier);
        } else {
            s_ma.mem[0] = base;
            s_ma.mem[1] = base + half;
            s_ma.phys[0] = osConvertVirtToPhys(s_ma.mem[0]);
            s_ma.phys[1] = osConvertVirtToPhys(s_ma.mem[1]);
            s_ma.cap = half - 256u;
            s_ma.region = strcmp(atier, "LINEAR") == 0 ? 0u : 1u;
            snprintf(s_ma.tier, sizeof(s_ma.tier), "%s", atier);
            memset(base, 0, 2u * half);
            if (s_ma.phys[0] == 0 || s_ma.phys[1] == 0 || (s_ma.phys[0] & 15u) != 0 || (s_ma.phys[1] & 15u) != 0) {
                PLOG_W("mapgpu: the arena has no physical address: off");
            } else {
                s_ma.on = 1;
                plat_gpu_clean(base, 2u * half);
                PLOG_I("mapgpu=1: map arena 2 x %lu KB in %s (switch mapgputier=%d%s), layout blocks held, draws merged", (unsigned long)(half >> 10),
                       atier, tsw, emu ? ", emulator: QTM not used" : "");
            }
        }
    }
    s_ck_vu.direct = 1;
    s_ck_rvu.direct = 1;
    const int rows[4] = {s_uloc_vscale, s_uloc_texsel, s_uloc_texsel + 1, s_uloc_texsel + 2};
    for (int i = 0; i < 4; i++) {
        if (rows[i] < 0 || rows[i] >= 96) {
            PLOG_W("gxchunk: scale row %d out of range: off", rows[i]);
            return 0;
        }
        s_ck.smask[rows[i] >> 5] |= 1u << (rows[i] & 31);
    }
    if (s_chunk == 2 || s_immfl == 2) {
        s_ck_ma = malloc(sizeof(PicaModel));
        s_ck_mb = malloc(sizeof(PicaModel));
        for (int i = 0; i < 2; i++) {
            s_rec[i].ckr = malloc(CK_VREG * sizeof(CkReg));
            s_rec[i].ckref = malloc(s_oh_words * 4);
            s_rec[i].ckend = malloc(CK_VEND * 2 * 4);
            if (s_rec[i].ckr == NULL || s_rec[i].ckref == NULL || s_rec[i].ckend == NULL) {
                s_ck_ma = NULL;
            }
        }
        if (s_ck_ma == NULL || s_ck_mb == NULL) {
            PLOG_W("gxchunk=2 / gximmfl=2: no memory for the verify buffers: off");
            return 0;
        }
    }
    PLOG_I("gxchunk=%d: batch chunks (%lu KB, %s), the frame list submitted as command lists (%s)%s", s_chunk,
           (unsigned long)kb, tier, s_ck_tier_linear ? "linear memory" : "outside linear memory, flushed per record",
           s_chunk == 2 ? ", per-draw words compared through the register model" : "");
    if (s_call) {
        PLOG_I("gxcall=%d: whole batch chunks called from the frame list (CMDBUF_JUMP1, return by JUMP0), store in two "
               "halves of %lu KB%s",
               s_call, (unsigned long)(s_ck.cap >> 8), s_chunk == 2 ? ", calls expanded for the register-model compare" : "");
    }
    return 1;
}

/* gxonehop=2, render thread after a mono record: the one-hop words (side list; a capture's words from the replay's
 * own table, also handed back to the recording thread) against the words the replay wrote itself. */
static void ohv_compare(Record* r) {
    if (s_ohv_on != 1 || r->side_used > OH_SIDE_BYTES) {
        s_orst.unresolved++;
        return;
    }
    u32 pos = 0, ncmd = 0;
    int bad = 0;
    for (u8* p = r->side; p < r->side + r->side_used && !bad;) {
        CmdHead* h = (CmdHead*)p;
        u8* body = p + sizeof(CmdHead);
        p = body + h->size;
        ncmd++;
        const u32* w;
        u32 n;
        if (h->type == CMD_OH_WORDS) {
            w = ((const OhWords*)body)->w;
            n = ((const OhWords*)body)->n;
        } else if (h->type == CMD_OH_CAPTURE) {
            OhCap* b = (OhCap*)body;
            DTab* t = &s_dtab[b->cls];
            u32* e = dtab_find(t, b->key, dkey_hash(b->key, t->keyw));
            if (e == NULL) {
                s_orst.unresolved++;
                if (s_orst.logged++ < 8) {
                    PLOG_W("gxonehop verify: record %lu, side command %lu: a %s block the replay's table does not hold "
                           "(key %08lx %08lx %08lx %08lx): not compared",
                           (unsigned long)r->seq, (unsigned long)ncmd, k_dc_name[b->cls], (unsigned long)b->key[0],
                           (unsigned long)b->key[1], (unsigned long)b->key[2], (unsigned long)b->key[3]);
                    if (b->cls == DC_TEX) {
                        for (int u = 0; u < 3; u++) {
                            u32 hh = b->dbg[u] < MAX_TEX ? b->dbg[u] : 0;
                            PLOG_W("gxonehop verify:   unit %d handle %lu: key data %08lx, now %08lx live %d pending %d target %d",
                                   u, (unsigned long)b->dbg[u], (unsigned long)b->key[6 * u],
                                   (unsigned long)(uintptr_t)s_tex[hh].tex.data, s_tex[hh].live, s_tex[hh].pending_free,
                                   s_tex[hh].is_target);
                        }
                        for (u32 s = 0; s < t->slots; s++) {
                            const u32* x = t->mem + (size_t)s * t->stride + 3;
                            if (x[-2] != 0 && (x[0] == b->key[0] || x[6] == b->key[0] || x[12] == b->key[0])) {
                                PLOG_W("gxonehop verify:   replay entry %lu: %08lx %08lx %08lx %08lx %08lx %08lx | %08lx | "
                                       "%08lx; key %08lx %08lx %08lx %08lx %08lx %08lx",
                                       (unsigned long)s, (unsigned long)x[0], (unsigned long)x[1], (unsigned long)x[2],
                                       (unsigned long)x[3], (unsigned long)x[4], (unsigned long)x[5], (unsigned long)x[6],
                                       (unsigned long)x[12], (unsigned long)b->key[0], (unsigned long)b->key[1],
                                       (unsigned long)b->key[2], (unsigned long)b->key[3], (unsigned long)b->key[4],
                                       (unsigned long)b->key[5]);
                            }
                        }
                    }
                }
                return;
            }
            w = e + 3 + t->keyw;
            n = e[1];
            if (b->ref == NULL && n <= OH_CAPW) {
                memcpy(b->res, w, n * 4);
                b->n = n;
            }
        } else {
            continue;
        }
        u32 k = 0;
        if (pos + n > s_ohv_gn) {
            bad = 1;
        } else {
            while (k < n && w[k] == s_ohv_g[pos + k]) {
                k++;
            }
            bad = k < n;
        }
        if (bad && s_orst.logged++ < 8) {
            PLOG_W("gxonehop verify: record %lu, side command %lu (%s, %lu words) differs at word %lu of %lu: one-hop "
                   "%08lx, replay %08lx",
                   (unsigned long)r->seq, (unsigned long)ncmd, h->type == CMD_OH_WORDS ? "words" : "capture",
                   (unsigned long)n, (unsigned long)(pos + k), (unsigned long)s_ohv_gn,
                   (unsigned long)(k < n ? w[k] : 0), (unsigned long)(pos + k < s_ohv_gn ? s_ohv_g[pos + k] : 0));
        }
        pos += n;
    }
    if (!bad && pos != s_ohv_gn) {
        bad = 1;
        if (s_orst.logged++ < 8) {
            PLOG_W("gxonehop verify: record %lu: one-hop %lu words, replay %lu", (unsigned long)r->seq,
                   (unsigned long)pos, (unsigned long)s_ohv_gn);
        }
    }
    s_orst.checks++;
    s_orst.mismatches += bad;
    s_orst.cmp_words += pos;
}

static int oh_init(void) {
    /* the encoder against libctru's GPUCMD_Add (this thread owns citro3d's buffer until the render thread starts) */
    static u32 a[1100], b[1100], v[600];
    for (u32 i = 0; i < 600; i++) {
        v[i] = 0x9E3779B9u * (i + 1);
    }
    u32 *buf, size, off;
    GPUCMD_GetBuffer(&buf, &size, &off);
    for (u32 len = 0; len <= 520; len++) {
        for (int inc = 0; inc < 2; inc++) {
            u32 hdr = GPUCMD_HEADER(inc, 0xF, GPUREG_VSH_FLOATUNIFORM_DATA);
            GPUCMD_SetBuffer(a, 1100, 0);
            GPUCMD_Add(hdr, v, len);
            u32 n1 = gpuCmdBufOffset;
            u32 n2 = (u32)(enc_add(b, hdr, v, len) - b);
            if (n1 != n2 || memcmp(a, b, n1 * 4) != 0) {
                GPUCMD_SetBuffer(buf, size, off);
                PLOG_W("gxonehop: the command encoder differs from GPUCMD_Add (%lu parameters: %lu words, libctru %lu): off",
                       (unsigned long)len, (unsigned long)n2, (unsigned long)n1);
                return 0;
            }
        }
    }
    GPUCMD_SetBuffer(buf, size, off);
    /* larger than gxdirect's: with 512 texture slots a few keys of gor_01 were evicted within every frame */
    static const u16 k_slots[DC_N] = {512, 2048, 512, 1024};
    static const u16 k_keyw[DC_N] = {DK_TEV, DK_TEX, DK_PIX, DK_LAY};
    static const u16 k_capw[DC_N] = {44, 32, 48, 76};
    for (int c = 0; c < DC_N; c++) {
        DTab* t = &s_otab[c];
        t->slots = k_slots[c];
        t->keyw = k_keyw[c];
        t->capw = k_capw[c];
        t->stride = 3 + t->keyw + t->capw;
        if (s_one == 1 && c != DC_LAY) {
            continue; /* gxone=1: the three state classes go by id; only the layout keeps its table */
        }
        t->mem = calloc((size_t)t->slots * t->stride, 4);
        if (t->mem == NULL) {
            PLOG_W("gxonehop: no memory for the tables: off");
            return 0;
        }
    }
    u32 kb = (u32)plat_switch_int("gxonehopkb", 512);
    if (kb < 64 || kb > 4096) {
        kb = 512;
    }
    s_oh_words = kb * 256u;
    int fl = -1; /* gxchunk: the frame list placement (the GPU reads the words) */
    if (s_chunk) {
        fl = plat_place_policy()
                 ? plat_place_register("gx frame list", 2u * s_oh_words * 4u, 16,
                                       PLAT_PREFS(PLAT_TIER_QTM, PLAT_TIER_LINEAR, PLAT_TIER_HEAP), PLAT_PF_GPU_READ)
                 : plat_place_register("gx frame list", 2u * s_oh_words * 4u, 16,
                                       PLAT_PREFS(PLAT_TIER_LINEAR, PLAT_TIER_HEAP), PLAT_PF_GPU_READ);
        const char* tier = "none";
        if (fl >= 0) {
            plat_place_info(fl, NULL, NULL, NULL, &tier);
        }
        if (fl < 0 || strcmp(tier, "HEAP") == 0) {
            PLOG_W("gxchunk: the frame list is not in memory the GPU reads (%s): off", tier);
            s_chunk = 0;
        }
        s_ck_tier_linear = strcmp(tier, "LINEAR") == 0;
    }
    for (int i = 0; i < 2; i++) {
        s_rec[i].ow = fl >= 0 ? plat_place_alloc(fl, s_oh_words * 4, 16) : memalign(16, s_oh_words * 4);
        s_rec[i].side = s_onehop == 2 ? malloc(OH_SIDE_BYTES) : NULL;
        if (s_rec[i].ow == NULL || (s_onehop == 2 && s_rec[i].side == NULL)) {
            PLOG_W("gxonehop: no memory for two %lu KB word arenas: off", (unsigned long)kb);
            return 0;
        }
    }
    if (s_onehop == 2) {
        s_ohv_gcap = s_oh_words;
        s_ohv_g = malloc(s_ohv_gcap * 4);
        if (s_ohv_g == NULL) {
            PLOG_W("gxonehop=2: no memory for the compare buffer: off");
            return 0;
        }
    }
    PLOG_I("gxonehop=%d: the recording thread writes the shader path's words (2 x %lu KB arenas)%s", s_onehop,
           (unsigned long)kb, s_onehop == 2 ? ", compared with the gxdirect replay's" : "");
    return 1;
}

static void oh_log(void) {
    static u32 n;
    if (!s_onehop || s_dlog_every == 0 || ++n < s_dlog_every) {
        return;
    }
    u32 f = n;
    n = 0;
    PLOG_I("gxonehop frame %lu: per frame %lu draws (%lu merged, %lu skipped), kept tev %lu tex %lu pix %lu lay %lu, "
           "captures %lu refs %lu, flushes %lu, unif ops %lu, marks %lu, states %lu, runs %lu, render words %lu",
           (unsigned long)s_frame_counter, (unsigned long)(s_ost.draws / f), (unsigned long)(s_ost.merged / f),
           (unsigned long)(s_ost.skipped / f), (unsigned long)(s_ost.copied[0] / f), (unsigned long)(s_ost.copied[1] / f),
           (unsigned long)(s_ost.copied[2] / f), (unsigned long)(s_ost.copied[3] / f), (unsigned long)(s_ost.caps / f),
           (unsigned long)(s_ost.refs / f), (unsigned long)(s_ost.flushes / f), (unsigned long)(s_ost.ops / f),
           (unsigned long)(s_ost.marks / f), (unsigned long)(s_ost.states / f), (unsigned long)(s_ost.chunks / f),
           (unsigned long)(s_orst.words / f));
    if (s_vshent) {
        PLOG_I("vsh variants per frame: %lu uniform blocks changed the texture-unit pattern, %lu entry writes, %lu unif ops, %lu runs",
               (unsigned long)(s_ost.vchg / f), (unsigned long)(s_ost.entw / f), (unsigned long)(s_ost.ops / f),
               (unsigned long)(s_ost.chunks / f));
    }
    if ((s_orst.caps | s_orst.refs | s_orst.marks | s_orst.checks | s_orst.mismatches | s_orst.unresolved |
         s_orst.cmp_words) != 0)
    PLOG_I("gxonehop frame %lu, in %lu frames: render runs %lu words %lu captures %lu refs %lu marks used %lu; verify "
           "records %lu mismatches %lu not compared %lu words %lu",
           (unsigned long)s_frame_counter, (unsigned long)f, (unsigned long)s_orst.chunks, (unsigned long)s_orst.words,
           (unsigned long)s_orst.caps, (unsigned long)s_orst.refs, (unsigned long)s_orst.marks,
           (unsigned long)s_orst.checks, (unsigned long)s_orst.mismatches, (unsigned long)s_orst.unresolved,
           (unsigned long)s_orst.cmp_words);
    if (s_one) {
        one_log(f);
    }
    if (s_chunk) {
        ck_log(f);
    }
    memset(&s_ost, 0, sizeof(s_ost));
    u32 logged = s_orst.logged;
    memset(&s_orst, 0, sizeof(s_orst)); /* the render thread's counters: racy, for the log only */
    s_orst.logged = logged;
}

static Record* s_render_rec; /* the record render_record replays (render thread), for gpudump_note */
static void gpudump_note(void) {
    Record* r = s_render_rec;
    if (r != NULL) {
        plat_gpudump_record(r->seq, r->frame, r->verts, r->nverts * (u32)sizeof(PlatGpuVertex), r->idx, r->nidx * 2u);
    }
}

/* ---- gpuhangloc=N: where the GPU stops (Debug mode; temporary: remove after the hang is located) ----
 *
 * A hang dump holds the whole command list but not where the PICA stopped. With gpuhangloc=N the render thread cuts each
 * C3D frame's command list into chunks of N draws (C3D_FrameSplit at a command boundary: one GX_ProcessCommandList entry
 * per chunk) and keeps a ring of {frame, record, part, chunk, first draw, last draw, GX entry index}. libctru's GX queue
 * (the first member of citro3d's __C3D_Context; field offsets read in libctru's gxqueue.o) counts submitted (curEntry)
 * and completed (lastEntry, one per P3D/PPF/PSC0/DMA completion interrupt) entries. The queue is stopped during the
 * frame and runs at C3D_FrameEnd, so after a hang `lastEntry` is the entry the GPU is stuck in. hangloc_report maps it
 * to a chunk. Draw numbers are the draw triggers (GPUREG 0x22E / 0x22F writes) of the part's command list from 0: the
 * numbers tools/port3ds/gpu_cmd_diff.py --draws prints for <tag>_f<frame>_r<seq>[_p<part>].bin of the same part (a part
 * is one C3D frame of the record: a mid-frame drain starts the next). Splits stop once the record's GX entries reach the
 * cap ck_submit uses (20 of 32): the rest of that frame is one chunk (counted in the stats line). */
#define HL_RING 512
typedef struct {
    u32 frame, seq, epoch, first, last; /* last < first: no draw in the chunk */
    u16 part, chunk, entry;
    u8 final, done;
} HlChunk;
static HlChunk s_hl_ring[HL_RING];
static volatile u32 s_hl_head;  /* chunks pushed in all */
static volatile u32 s_hl_epoch; /* C3D frames begun; a chunk carries the epoch of the frame it belongs to */
static u32 s_hl_n;              /* switch gpuhangloc */
static u32 s_hl_scan, s_hl_draws, s_hl_first, s_hl_chunk, s_hl_part, s_hl_frame, s_hl_seq, s_hl_exh;
static u32 *s_hl_base, *s_hl_cur;
extern const u32* plat_gpudump_frame_base; /* gpudump.c: not NULL: record the list from here, not from the last split */
static u32 s_hl_stat_chunks, s_hl_stat_done, s_hl_stat_frames, s_hl_stat_exh, s_hl_stat_maxdraws, s_hl_stat_present;

/* the queue of the frame being located: citro3d's, or gxsubmit's own for a native frame */
static gxCmdQueue_s* volatile s_hl_q;
static gxCmdQueue_s* hl_queue(void) { return s_hl_q != NULL ? s_hl_q : (gxCmdQueue_s*)(void*)__C3D_Context; }

/* ---- gpuprof=N: GPU time per chunk (Debug mode; a Debug tool, docs/PORT_3DS_SWITCHES.md) ----
 *
 * Uses gpuhangloc's chunking (N draws per GX queue entry). The queue runs only at C3D_FrameEnd, entry after entry, so the
 * time between two completions is the GPU time of the entry. A sampler thread (not the game or render thread) reads the
 * queue's `lastEntry` every 100 us and stamps the tick each entry is seen completed (error up to one poll step); when the
 * queue has finished, it turns the frame's chunks into per-chunk ms. The render thread only walks the command words it
 * already scans for draw triggers: a shadow of the PICA registers (render target, texture 0, blend, depth, primitive,
 * vertex count) and per chunk sums of what the draws in it used. Owner ids (gxown) live on the game thread and a record
 * replays later, so the "owner" table is the pass class: render target size, depth test, blend and texture on/off. Every
 * 60 frames: the 10 slowest chunks and the table. The split itself adds one GX entry and interrupt per chunk: the sum
 * of chunks is a little above the unsplit frame time. Fixed memory only. */
typedef struct {
    u32 draws, verts;
    u16 rt_w, rt_h, tw, th;
    u8 tfmt, tvram, prim, pad;
    u16 ntex, nblend, ndepth, ndzw, tchg, rt_chg; /* u16: a native frame's map chunk holds 660 draws; u8 counters stuck at 255 made its majority tests read 0 */
    u32 us; /* GPU time, filled when the frame is finalized */
} GpChunk;
static GpChunk s_gp_ring[HL_RING], s_gp_acc;
static int s_gp_on;
static struct { /* shadow of the PICA registers the profile reads */
    u32 texen, tdim, taddr, ttype, colop, blendf, dmask, nvert, prim, cdim, caddr;
} s_gp_reg;
static u32 s_gp_last_taddr = 0xFFFFFFFFu, s_gp_first_rt;
static volatile u32 s_gp_ent_w[64]; /* native submit: the words of each queue entry that is a list (0: a transfer) */
static volatile u32 s_gp_t_lo[64]; /* sampler: tick (low 32 bits) each queue entry was seen completed */

#define GP_TOP 10
#define GP_SMALL_WORDS 128u /* a list of at most this many words is a "small" entry (a flush, a mark, a clear) */
#define GP_CLS 24
typedef struct {
    GpChunk c;
    HlChunk h;
    u32 frame_us;
} GpTop;
typedef struct {
    u16 rt_w, rt_h;
    u8 depth, blend, tex;
    u32 us, draws, verts, chunks;
} GpCls;
static struct { /* the sampler thread's window (only that thread touches it) */
    u32 frames, lost, frame_us, chunk_us, other_us;
    u32 ents, small_n, small_us, big_n, big_us, xfer_n, xfer_us, idle_us, late_us, flush_us; /* native submit */
    u32 ncls;
    GpTop top[GP_TOP];
    u32 ntop;
    GpCls cls[GP_CLS];
} s_gpw;

static void gp_draw(void) {
    GpChunk* a = &s_gp_acc;
    a->draws++;
    a->verts += s_gp_reg.nvert & 0xFFFFu;
    a->prim |= (u8)(1u << ((s_gp_reg.prim >> 8) & 3u));
    u32 rt_w = s_gp_reg.cdim & 0xFFFu, rt_h = ((s_gp_reg.cdim >> 12) & 0xFFFu) + 1;
    if (a->draws == 1) {
        a->rt_w = (u16)rt_w;
        a->rt_h = (u16)rt_h;
        s_gp_first_rt = s_gp_reg.caddr;
    } else if (s_gp_reg.caddr != s_gp_first_rt || rt_w != a->rt_w || rt_h != a->rt_h) {
        if (a->rt_chg < 65535) {
            a->rt_chg++;
        }
    }
    if (s_gp_reg.texen & 1u) {
        if (a->ntex < 65535) {
            a->ntex++;
        }
        u32 tw = (s_gp_reg.tdim >> 16) & 0x7FFu, th = s_gp_reg.tdim & 0x7FFu;
        if (a->ntex == 1 || tw * th > (u32)a->tw * a->th) { /* the largest texture of the chunk's draws */
            a->tw = (u16)tw;
            a->th = (u16)th;
            a->tfmt = (u8)(s_gp_reg.ttype & 0xFu);
            a->tvram = (u8)(s_gp_reg.taddr >= 0x03000000u && s_gp_reg.taddr < 0x030C0000u);
        }
        if (s_gp_reg.taddr != s_gp_last_taddr && a->tchg < 65535) {
            a->tchg++;
        }
        s_gp_last_taddr = s_gp_reg.taddr;
    }
    u32 sc = (s_gp_reg.blendf >> 16) & 0xFu, dc = (s_gp_reg.blendf >> 20) & 0xFu;
    if ((s_gp_reg.colop & 0x100u) && !(sc == 1 && dc == 0) && a->nblend < 65535) {
        a->nblend++;
    }
    if ((s_gp_reg.dmask & 1u) && a->ndepth < 65535) {
        a->ndepth++;
    }
    if ((s_gp_reg.dmask & 0x1000u) && a->ndzw < 65535) {
        a->ndzw++;
    }
}

static u32* gp_slot(u32 reg) {
    switch (reg) {
    case 0x080: return &s_gp_reg.texen;
    case 0x082: return &s_gp_reg.tdim;
    case 0x085: return &s_gp_reg.taddr;
    case 0x08E: return &s_gp_reg.ttype;
    case 0x100: return &s_gp_reg.colop;
    case 0x101: return &s_gp_reg.blendf;
    case 0x11D: return &s_gp_reg.caddr;
    case 0x11E: return &s_gp_reg.cdim;
    case 0x107: return &s_gp_reg.dmask;
    case 0x228: return &s_gp_reg.nvert;
    case 0x25E: return &s_gp_reg.prim;
    default: return NULL;
    }
}

/* mask: the command's byte-enable nibble (citro3d's masked writes change some bytes of a register only) */
static void gp_reg(u32 reg, u32 v, u32 mask) {
    if (reg == 0x22E || reg == 0x22F) {
        gp_draw();
        return;
    }
    u32* slot = gp_slot(reg);
    if (slot != NULL) {
        u32 m = ((mask & 1u) ? 0xFFu : 0) | ((mask & 2u) ? 0xFF00u : 0) | ((mask & 4u) ? 0xFF0000u : 0) |
                ((mask & 8u) ? 0xFF000000u : 0);
        *slot = (*slot & ~m) | (v & m);
    }
}

/* the complete commands w[0..n) (framing as hl_triggers) */
static void gp_walk(const u32* w, u32 n) {
    u32 i = 0;
    while (i + 1 < n) {
        u32 hdr = w[i + 1], reg = hdr & 0xFFFF, mask = (hdr >> 16) & 0xF, extra = (hdr >> 20) & 0xFF, consec = hdr >> 31;
        if (i + 2 + extra > n) {
            break;
        }
        for (u32 k = 0; k <= extra; k++) {
            gp_reg(consec ? reg + k : reg, k == 0 ? w[i] : w[i + 1 + k], mask);
        }
        i += 2 + extra + ((extra + 2) & 1);
    }
}

/* in hl_push: the open chunk's sums belong to the chunk pushed at ring slot `head` */
static void gp_commit(u32 head) {
    s_gp_ring[head % HL_RING] = s_gp_acc;
    memset(&s_gp_acc, 0, sizeof(s_gp_acc));
}

static u32 gp_us(u64 ticks) { return (u32)(ticks * 1000000ull / SYSCLOCK_ARM11); }

static const char* gp_fmt(u32 f) {
    static const char* const n[16] = {"RGBA8", "RGB8", "RGB5A1", "RGB565", "RGBA4", "LA8", "HILO8", "L8",
                                      "A8",    "LA4",  "L4",     "A4",     "ETC1",  "ETC1A4", "?", "?"};
    return n[f & 15];
}

static void gp_class_add(const GpChunk* c) {
    u8 d = c->ndepth * 2 > c->draws, b = c->nblend * 2 > c->draws, t = c->ntex * 2 > c->draws;
    u32 i;
    for (i = 0; i < s_gpw.ncls; i++) {
        GpCls* k = &s_gpw.cls[i];
        if (k->rt_w == c->rt_w && k->rt_h == c->rt_h && k->depth == d && k->blend == b && k->tex == t) {
            break;
        }
    }
    if (i == s_gpw.ncls) {
        if (i == GP_CLS) {
            i = GP_CLS - 1; /* overflow: the last row collects the rest */
        } else {
            s_gpw.ncls++;
            s_gpw.cls[i] = (GpCls){c->rt_w, c->rt_h, d, b, t, 0, 0, 0, 0};
        }
    }
    s_gpw.cls[i].us += c->us;
    s_gpw.cls[i].draws += c->draws;
    s_gpw.cls[i].verts += c->verts;
    s_gpw.cls[i].chunks++;
}

static void gp_log_window(void) {
    u32 f = s_gpw.frames ? s_gpw.frames : 1;
    PLOG_I("gpuprof: N=%lu, %lu frames: GPU %lu.%02lu ms/frame (chunk lists %lu.%02lu, other entries %lu.%02lu: copies, transfers, "
           "present), frames not timed %lu",
           (unsigned long)s_hl_n, (unsigned long)s_gpw.frames, (unsigned long)(s_gpw.frame_us / f / 1000),
           (unsigned long)(s_gpw.frame_us / f / 10 % 100), (unsigned long)(s_gpw.chunk_us / f / 1000),
           (unsigned long)(s_gpw.chunk_us / f / 10 % 100), (unsigned long)(s_gpw.other_us / f / 1000),
           (unsigned long)(s_gpw.other_us / f / 10 % 100), (unsigned long)s_gpw.lost);
#define GP_MS(x) (unsigned long)((x) / f / 1000), (unsigned long)((x) / f / 10 % 100)
    PLOG_I("gpuprof: GX entries per frame %lu.%02lu: lists over %u words %lu.%02lu (%lu.%02lu ms), lists up to %u words %lu.%02lu "
           "(%lu.%02lu ms), transfers %lu.%02lu (%lu.%02lu ms) | GPU idle before the run %lu.%02lu ms (record late %lu.%02lu, "
           "heap flush %lu.%02lu)",
           (unsigned long)(s_gpw.ents / f), (unsigned long)(s_gpw.ents * 100 / f % 100), (unsigned)GP_SMALL_WORDS,
           (unsigned long)(s_gpw.big_n / f), (unsigned long)(s_gpw.big_n * 100 / f % 100), GP_MS(s_gpw.big_us),
           (unsigned)GP_SMALL_WORDS, (unsigned long)(s_gpw.small_n / f), (unsigned long)(s_gpw.small_n * 100 / f % 100),
           GP_MS(s_gpw.small_us), (unsigned long)(s_gpw.xfer_n / f), (unsigned long)(s_gpw.xfer_n * 100 / f % 100),
           GP_MS(s_gpw.xfer_us), GP_MS(s_gpw.idle_us), GP_MS(s_gpw.late_us), GP_MS(s_gpw.flush_us));
#undef GP_MS
    for (u32 i = 0; i < s_gpw.ntop; i++) {
        const GpTop* t = &s_gpw.top[i];
        PLOG_I("gpuprof: top%lu %lu.%03lu ms: rec %lu frame %lu part %u chunk %u entry %u draws %lu-%lu (%lu, %lu verts) prim %s%s%s "
               "rt %ux%u%s largest tex %ux%u %s %s (%u of %lu draws textured, %u texture changes) blend %u depth %u dwrite %u (of %lu) frame %lu.%02lu ms",
               (unsigned long)(i + 1), (unsigned long)(t->c.us / 1000), (unsigned long)(t->c.us % 1000),
               (unsigned long)t->h.seq, (unsigned long)t->h.frame, t->h.part, t->h.chunk, t->h.entry,
               (unsigned long)t->h.first, (unsigned long)t->h.last, (unsigned long)t->c.draws, (unsigned long)t->c.verts,
               (t->c.prim & 1) ? "T" : "", (t->c.prim & 2) ? "S" : "", (t->c.prim & 12) ? "F/G" : "", t->c.rt_w, t->c.rt_h,
               t->c.rt_chg ? " (changes)" : "", t->c.tw, t->c.th, t->c.ntex ? gp_fmt(t->c.tfmt) : "none",
               t->c.ntex ? (t->c.tvram ? "VRAM" : "linear") : "-", t->c.ntex, (unsigned long)t->c.draws, t->c.tchg, t->c.nblend,
               t->c.ndepth, t->c.ndzw, (unsigned long)t->c.draws, (unsigned long)(t->frame_us / 1000),
               (unsigned long)(t->frame_us / 10 % 100));
    }
    /* the class table, slowest first */
    u8 used[GP_CLS] = {0};
    for (u32 r = 0; r < s_gpw.ncls && r < 12; r++) {
        u32 best = GP_CLS;
        for (u32 i = 0; i < s_gpw.ncls; i++) {
            if (!used[i] && (best == GP_CLS || s_gpw.cls[i].us > s_gpw.cls[best].us)) {
                best = i;
            }
        }
        if (best == GP_CLS) {
            break;
        }
        used[best] = 1;
        const GpCls* k = &s_gpw.cls[best];
        PLOG_I("gpuprof: pass rt %ux%u depth %u blend %u tex %u: %lu.%02lu ms/frame, %lu draws/frame, %lu verts/frame, %lu chunks",
               k->rt_w, k->rt_h, k->depth, k->blend, k->tex, (unsigned long)(k->us / f / 1000),
               (unsigned long)(k->us / f / 10 % 100), (unsigned long)(k->draws / f), (unsigned long)(k->verts / f),
               (unsigned long)k->chunks);
    }
    s_gpw.frames = s_gpw.lost = s_gpw.frame_us = s_gpw.chunk_us = s_gpw.other_us = s_gpw.ntop = s_gpw.ncls = 0;
    s_gpw.ents = s_gpw.small_n = s_gpw.small_us = s_gpw.big_n = s_gpw.big_us = s_gpw.xfer_n = s_gpw.xfer_us = 0;
    s_gpw.idle_us = s_gpw.late_us = s_gpw.flush_us = 0;
}

/* sampler thread: the queue of epoch `ep` finished; t0 = tick the first entry started, nent = entries */
static void gp_finalize(u32 ep, u32 t0, u32 nent) {
    u32 dur[64];
    u32 prev = t0, total = 0, in_chunks = 0;
    for (u32 e = 0; e < nent && e < 64; e++) {
        u32 t = s_gp_t_lo[e];
        dur[e] = gp_us((u32)(t - prev));
        prev = t;
        total += dur[e];
    }
    for (u32 e = 0; e < nent && e < 64; e++) {
        u32 lw = s_gp_ent_w[e];
        s_gpw.ents++;
        if (lw == 0) {
            s_gpw.xfer_n++, s_gpw.xfer_us += dur[e];
        } else if (lw <= GP_SMALL_WORDS) {
            s_gpw.small_n++, s_gpw.small_us += dur[e];
        } else {
            s_gpw.big_n++, s_gpw.big_us += dur[e];
        }
    }
    s_gpw.idle_us += s_ns_idle_last;
    s_gpw.late_us += s_ns_late_last;
    s_gpw.flush_us += s_ns_flush_last;
    u32 head = __atomic_load_n(&s_hl_head, __ATOMIC_ACQUIRE);
    u32 lo = head > HL_RING ? head - HL_RING : 0;
    u32 fus = total;
    for (u32 i = lo; i < head; i++) {
        const HlChunk* h = &s_hl_ring[i % HL_RING];
        if (h->epoch != ep || h->entry >= nent || h->entry >= 64) {
            continue;
        }
        GpChunk* c = &s_gp_ring[i % HL_RING];
        c->us = dur[h->entry];
        in_chunks += c->us;
        gp_class_add(c);
        u32 pos = s_gpw.ntop;
        if (pos < GP_TOP) {
            s_gpw.ntop++;
        } else if (c->us <= s_gpw.top[GP_TOP - 1].c.us) {
            continue;
        } else {
            pos = GP_TOP - 1;
        }
        while (pos > 0 && s_gpw.top[pos - 1].c.us < c->us) {
            s_gpw.top[pos] = s_gpw.top[pos - 1];
            pos--;
        }
        s_gpw.top[pos] = (GpTop){*c, *h, fus};
    }
    s_gpw.frames++;
    s_gpw.frame_us += total;
    s_gpw.chunk_us += in_chunks;
    s_gpw.other_us += total > in_chunks ? total - in_chunks : 0;
    if (s_gpw.frames >= 60) {
        gp_log_window();
    }
}

static void gp_sampler(void* arg) {
    (void)arg;
    u32 my_ep = 0xFFFFFFFFu, my_last = 0, t0 = 0;
    int fin = 0, started = 0;
    for (;;) {
        svcSleepThread(100000);
        if (__atomic_load_n(&s_render_quit, __ATOMIC_ACQUIRE)) {
            return;
        }
        const gxCmdQueue_s* q = hl_queue();
        u32 ep = __atomic_load_n(&s_hl_epoch, __ATOMIC_ACQUIRE);
        if (ep != my_ep) {
            if (my_ep != 0xFFFFFFFFu && !fin && started) {
                s_gpw.lost++; /* the frame's queue was cleared before the sampler saw it finish */
            }
            my_ep = ep;
            my_last = 0;
            fin = started = 0;
        }
        u32 num = q->numEntries, cur = q->curEntry, last = q->lastEntry;
        if (fin || num == 0 || last < my_last || num > 64) {
            continue;
        }
        u32 now = (u32)svcGetSystemTick();
        if (!started && cur > 0) {
            started = 1;
            t0 = now;
        }
        if (!started) {
            continue;
        }
        for (u32 e = my_last; e < last; e++) {
            s_gp_t_lo[e] = now;
        }
        my_last = last;
        if (last >= num && cur >= num) {
            fin = 1;
            gp_finalize(ep, t0, num);
        }
    }
}

/* Draw triggers in the command words w[0..n) (framing as gpu_cmd_diff.py and gpudump.c's mem_walk); *used: the words of
 * the complete commands (a command cut at n is left for the next scan). */
static u32 hl_triggers(const u32* w, u32 n, u32* used) {
    u32 t = 0, i = 0;
    while (i + 1 < n) {
        u32 hdr = w[i + 1], reg = hdr & 0xFFFF, extra = (hdr >> 20) & 0xFF, consec = hdr >> 31;
        if (i + 2 + extra > n) {
            break;
        }
        if (consec) {
            t += (reg <= 0x22E && 0x22E <= reg + extra) + (reg <= 0x22F && 0x22F <= reg + extra);
        } else if (reg == 0x22E || reg == 0x22F) {
            t += extra + 1;
        }
        i += 2 + extra + ((extra + 2) & 1);
    }
    *used = i;
    if (s_gp_on) {
        gp_walk(w, i);
    }
    return t;
}

static void hl_push(u32 entry, u32 first, u32 last, int final) {
    HlChunk* c = &s_hl_ring[s_hl_head % HL_RING];
    *c = (HlChunk){s_hl_frame, s_hl_seq, s_hl_epoch, first, last, (u16)s_hl_part, (u16)s_hl_chunk, (u16)entry, (u8)final, 0};
    s_hl_chunk++;
    s_hl_stat_chunks++;
    if (s_gp_on) {
        gp_commit(s_hl_head);
    }
    __atomic_store_n(&s_hl_head, s_hl_head + 1, __ATOMIC_RELEASE);
}

/* GPUCMD_Split (libctru, every C3D_FrameSplit) moves gpuCmdBuf on by the words of the list it ends and sets
 * gpuCmdBufOffset to 0; the lists of a frame follow each other in memory from s_hl_base. s_hl_cur is the list being
 * scanned, s_hl_scan the words of it counted. */
static void hl_scan_buffer(void) {
    u32 used;
    if (gpuCmdBuf != s_hl_cur) { /* a split since the last scan: the rest of the list it ended, then the new one */
        u32 words = (u32)(gpuCmdBuf - s_hl_cur);
        if (words > s_hl_scan) {
            s_hl_draws += hl_triggers(s_hl_cur + s_hl_scan, words - s_hl_scan, &used);
        }
        s_hl_cur = gpuCmdBuf;
        s_hl_scan = 0;
    }
    u32 off = gpuCmdBufOffset;
    if (off > s_hl_scan) {
        s_hl_draws += hl_triggers(gpuCmdBuf + s_hl_scan, off - s_hl_scan, &used);
        s_hl_scan += used;
    }
}

/* Render thread, right after C3D_FrameBegin returned (new_record: the first frame of a record, else a drain's). The
 * previous frame's queue ran to its end, so its chunks completed. */
static void hl_epoch_done(void) {
    u32 ep = s_hl_epoch, h = s_hl_head;
    for (u32 i = h; i > 0 && i + HL_RING > h; i--) {
        HlChunk* c = &s_hl_ring[(i - 1) % HL_RING];
        if (c->epoch != ep) {
            break;
        }
        if (!c->done) {
            c->done = 1;
            s_hl_stat_done++;
        }
    }
}

static void hangloc_begin(int new_record) {
    if (!s_hl_n) {
        return;
    }
    s_hl_q = NULL;
    u32 ep = s_hl_epoch, h = s_hl_head;
    for (u32 i = h; i > 0 && i + HL_RING > h; i--) {
        HlChunk* c = &s_hl_ring[(i - 1) % HL_RING];
        if (c->epoch != ep) {
            break;
        }
        if (!c->done) {
            c->done = 1;
            s_hl_stat_done++;
        }
    }
    s_hl_stat_frames++;
    if (s_hl_draws > s_hl_stat_maxdraws) {
        s_hl_stat_maxdraws = s_hl_draws;
    }
    Record* r = s_render_rec;
    s_hl_part = new_record ? 0 : s_hl_part + 1;
    s_hl_frame = r != NULL ? r->frame : 0;
    s_hl_seq = r != NULL ? r->seq : 0;
    s_hl_scan = s_hl_draws = s_hl_first = s_hl_chunk = s_hl_exh = 0;
    memset(&s_gp_acc, 0, sizeof(s_gp_acc));
    s_hl_base = s_hl_cur = gpuCmdBuf;
    plat_gpudump_frame_base = gpuCmdBuf; /* the hang dump holds the frame's whole list, so its draw numbers are the chunks' */
    __atomic_store_n(&s_hl_epoch, ep + 1, __ATOMIC_RELEASE);
}

/* Render thread, before a replay command: the words written so far are complete commands. */
static void hangloc_tick(void) {
    if (!s_hl_n) {
        return;
    }
    hl_scan_buffer();
    if (s_hl_draws - s_hl_first < s_hl_n) {
        return;
    }
    if (s_gx_entries + 2 > 20) {
        if (!s_hl_exh) {
            s_hl_exh = 1;
            s_hl_stat_exh++;
        }
        return; /* the rest of the frame is one chunk */
    }
    gxCmdQueue_s* q = hl_queue();
    u16 nb = q->numEntries;
    C3D_FrameSplit(0);
    if (q->numEntries != nb) {
        s_gx_entries++;
        hl_push(nb, s_hl_first, s_hl_draws - 1, 0);
        s_hl_first = s_hl_draws;
    }
}

/* ck_submit split the open chunk off (the entries before were nb). */
static void hangloc_split_note(u16 nb) {
    if (!s_hl_n) {
        return;
    }
    hl_scan_buffer();
    if (hl_queue()->numEntries != nb) {
        hl_push(nb, s_hl_first, s_hl_draws - 1, 0);
        s_hl_first = s_hl_draws;
    }
}

/* ck_submit queued a list of its own (words not in citro3d's buffer): a chunk of its own. */
static void hangloc_list_note(const u32* w, u32 nwords) {
    if (!s_hl_n) {
        return;
    }
    u32 used, t = hl_triggers(w, nwords, &used), first = s_hl_draws;
    s_hl_draws += t;
    hl_push(hl_queue()->numEntries - 1, first, s_hl_draws - 1, 0);
    s_hl_first = s_hl_draws;
}

/* Before C3D_FrameEnd: the open chunk is the list C3D_FrameEnd queues next (its entry is the next index). */
static void hangloc_end(void) {
    if (!s_hl_n) {
        return;
    }
    hl_scan_buffer();
    hl_push(hl_queue()->numEntries, s_hl_first, s_hl_draws - 1, 1);
    s_hl_first = s_hl_draws;
    s_hl_stat_present++;
    if (s_hl_stat_present % 120 == 0) {
        PLOG_I("hangloc: N=%lu: %lu frames, %lu chunks pushed, %lu completed, frames out of GX entries %lu, most draws in a frame %lu",
               (unsigned long)s_hl_n, (unsigned long)s_hl_stat_frames, (unsigned long)s_hl_stat_chunks,
               (unsigned long)s_hl_stat_done, (unsigned long)s_hl_stat_exh, (unsigned long)s_hl_stat_maxdraws);
    }
}

/* Game thread, on a GPU timeout, next to plat_gpudump_hang: the chunk the GPU is in, to the log and to
 * gpuhang/<hang stem>_loc.txt. Once per (frame, completed entries). While the render thread waits in C3D_FrameBegin
 * the epoch is still the hung frame's. */
static void hangloc_report(void) {
    if (!s_hl_n) {
        return;
    }
    static u32 s_key = 0xFFFFFFFFu;
    const gxCmdQueue_s* q = hl_queue();
    u32 ep = __atomic_load_n(&s_hl_epoch, __ATOMIC_ACQUIRE), head = __atomic_load_n(&s_hl_head, __ATOMIC_ACQUIRE);
    u32 total = q->numEntries, cur = q->curEntry, last = q->lastEntry;
    u32 key = ep * 64u + last;
    if (key == s_key) {
        return;
    }
    s_key = key;
    u32 lo = head > HL_RING ? head - HL_RING : 0, n = 0;
    HlChunk list[40];
    for (u32 i = lo; i < head && n < 40; i++) {
        const HlChunk* c = &s_hl_ring[i % HL_RING];
        if (c->epoch == ep) {
            list[n++] = *c;
        }
    }
    const HlChunk *done_c = NULL, *stuck = NULL;
    for (u32 i = 0; i < n; i++) {
        if (list[i].entry < last) {
            done_c = &list[i];
        } else if (stuck == NULL) {
            stuck = &list[i];
        }
    }
    char hdr[256];
    snprintf(hdr, sizeof(hdr),
             "hangloc: GX queue of frame epoch %lu: entries %lu, submitted %lu, completed %lu (record %lu, game frame %lu)",
             (unsigned long)ep, (unsigned long)total, (unsigned long)cur, (unsigned long)last,
             n ? (unsigned long)list[0].seq : 0ul, n ? (unsigned long)list[0].frame : 0ul);
    PLOG_W("%s", hdr);
    char path[96] = "";
    FILE* f = NULL;
    if (n) {
        mkdir("gpuhang", 0777);
        if (list[0].part) {
            snprintf(path, sizeof(path), "gpuhang/hang_f%lu_r%lu_p%lu_loc.txt", (unsigned long)list[0].frame,
                     (unsigned long)list[0].seq, (unsigned long)list[0].part);
        } else {
            snprintf(path, sizeof(path), "gpuhang/hang_f%lu_r%lu_loc.txt", (unsigned long)list[0].frame,
                     (unsigned long)list[0].seq);
        }
        f = fopen(path, "w");
        if (f != NULL) {
            fprintf(f, "%s\nN=%lu\nentry < completed: done; entry == completed: the GPU is in it; entry < submitted: sent to GX\n", hdr,
                    (unsigned long)s_hl_n);
        }
    }
    for (u32 i = 0; i < n; i++) {
        const HlChunk* c = &list[i];
        const char* st = c->entry < last    ? "completed"
                         : c->entry == last ? "STUCK (first not completed)"
                         : c->entry < cur   ? "submitted"
                                            : "queued";
        char line[160];
        if (c->last >= c->first) {
            snprintf(line, sizeof(line), "hangloc: part %u chunk %u entry %u draws %lu-%lu (%lu draws)%s: %s", c->part, c->chunk,
                     c->entry, (unsigned long)c->first, (unsigned long)c->last, (unsigned long)(c->last - c->first + 1),
                     c->final ? " [frame's last list]" : "", st);
        } else {
            snprintf(line, sizeof(line), "hangloc: part %u chunk %u entry %u no draw%s: %s", c->part, c->chunk, c->entry,
                     c->final ? " [frame's last list]" : "", st);
        }
        if (f != NULL) {
            fprintf(f, "%s\n", line);
        }
    }
    char sum[256];
    if (stuck != NULL && stuck->entry == last) {
        snprintf(sum, sizeof(sum), "hangloc: the GPU stops in part %u chunk %u (GX entry %lu): draws %lu-%lu; last completed chunk: ",
                 stuck->part, stuck->chunk, (unsigned long)last, (unsigned long)stuck->first, (unsigned long)stuck->last);
        if (done_c != NULL) {
            snprintf(sum + strlen(sum), sizeof(sum) - strlen(sum), "chunk %u (entry %u, draws %lu-%lu)", done_c->chunk, done_c->entry,
                     (unsigned long)done_c->first, (unsigned long)done_c->last);
        } else {
            snprintf(sum + strlen(sum), sizeof(sum) - strlen(sum), "none");
        }
    } else if (stuck != NULL) {
        snprintf(sum, sizeof(sum),
                 "hangloc: GX entry %lu is not a chunk list (a copy, transfer or fill); the next chunk is entry %u, draws %lu-%lu",
                 (unsigned long)last, stuck->entry, (unsigned long)stuck->first, (unsigned long)stuck->last);
    } else {
        snprintf(sum, sizeof(sum), "hangloc: all %lu chunk lists of the frame completed (%lu of %lu entries): the GPU is not in a chunk",
                 (unsigned long)n, (unsigned long)last, (unsigned long)total);
    }
    PLOG_W("%s", sum);
    if (f != NULL) {
        fprintf(f, "%s\n", sum);
        fclose(f);
        PLOG_W("hangloc: chunk list -> %s", path);
    }
}

static u64 s_begin_wait_acc; /* render thread: ticks in C3D_FrameBegin over this frame's records */
static u32 s_begin_records;

/* ---- Frame pacing ----
 *
 * The screen shows a new image at a top-screen vblank only when a swap (gfxScreenSwapBuffers, which citro3d
 * calls when the GX queue of a present has finished) was requested before it. libctru double-buffers: the
 * display transfer of a present writes the back buffer, which is the image on the screen until the last
 * requested swap is latched. So the one wait the screen needs is: before the C3D_FrameEnd that queues the
 * display transfer, the previous swap is latched (gspIsPresentPending is false).
 *
 * No wait before the replay (the old C3D_FrameSync waited for the next vblank of both screens and delayed the
 * image by one vblank; it stays only for gpusyncall). Before the present's C3D_FrameEnd, wait for one top
 * vblank only if the previous swap is still pending (the back buffer is still on the screen). The GPU starts
 * at once, the swap comes at the vblank after the GPU finishes. Game logic timing is unchanged (the game
 * thread still steps once per retrace in VIWaitForRetrace). Console A/B 2026-12-01 (build 964): gor_01 render
 * thread 14.9 -> 9.2 ms; battle frame 39.5 -> 34.3 ms.
 *
 * Counters (Debug mode only, from the vblank thread): per 60 vblanks the swaps that reached the screen
 * (shown), vblanks with no new image (repeats), swaps overwritten before a vblank (dropped), game frames, the
 * time from the game frame's end (plat_gpu_frame_end) to the vblank that showed it, and the render thread's
 * waits (GPU fence, vblank). */
static struct {
    u64 gpu_wait, vb_wait; /* render thread: ticks in C3D_FrameBegin's queue wait / in a vblank wait */
    u32 vb_waits;          /* vblank waits taken (before a present) */
} s_pace;
static volatile u64 s_pace_src;   /* render thread: t_end of the present whose C3D_FrameEnd is the latest */
static volatile u32 s_pace_swaps; /* top-screen swaps requested (citro3d's onQueueFinish, the pause screen) */
static u64 s_pace_ring[16];       /* t_end of swap n at [n & 15] */

void __real_gfxScreenSwapBuffers(gfxScreen_t scr, bool hasStereo);
void __wrap_gfxScreenSwapBuffers(gfxScreen_t scr, bool hasStereo) {
    if (scr == GFX_TOP) {
        u32 n = s_pace_swaps;
        s_pace_ring[n & 15] = s_pace_src;
        __atomic_store_n(&s_pace_swaps, n + 1, __ATOMIC_RELEASE);
    }
    __real_gfxScreenSwapBuffers(scr, hasStereo);
}

static volatile int s_skip_present_wait; /* vsync=0: a new image may replace a swap that is still pending */

void plat_gpu_skip_present_wait(int on) { s_skip_present_wait = on; }

static void pace_before_present(Record* r) {
    s_pace_src = r->t_end;
    if (s_sync_all || !s_gpu_fence || s_skip_present_wait) {
        return;
    }
    /* C3D_FrameBegin waited for the last queue, so its swap is requested already: pending means it is not on the
     * screen yet, and the display transfer queued below would write the buffer being scanned out. The count is
     * read first: a vblank between the two reads leaves pending false or the wait returns at once. */
    u32 vb = plat_vblank_count();
    if (gspIsPresentPending(GSP_SCREEN_TOP)) {
        u64 t = svcGetSystemTick();
        plat_vblank_wait_past(vb);
        u64 d = svcGetSystemTick() - t;
        s_pace.vb_wait += d;
        s_pace.vb_waits++;
        s_begin_wait_acc += d; /* the render line's "vblank wait" keeps meaning the time this thread waited */
    }
}

static struct {
    int init;
    u32 shown_through; /* swaps on the screen so far */
    u32 vblanks, shown, repeats, dropped, games0;
    u64 lat_sum, lat_max;
    u32 lat_n;
    u64 gpu_sum0; /* s_gpu_sum_t at the window start (kept over the memset below) */
} s_pv;
static PlatGpuPace s_pace_pub; /* the last full window, for the HUD */

void plat_gpu_pace(PlatGpuPace* out) { *out = s_pace_pub; }

/* vblank thread, after each top vblank (Debug mode only) */
void plat_gpu_pace_vblank(u64 now) {
    u32 req1 = __atomic_load_n(&s_pace_swaps, __ATOMIC_ACQUIRE);
    int pend = gspIsPresentPending(GSP_SCREEN_TOP);
    u32 req2 = __atomic_load_n(&s_pace_swaps, __ATOMIC_ACQUIRE);
    u32 through = pend ? req2 - 1 : req1;
    if (!s_pv.init) {
        s_pv.init = 1;
        s_pv.shown_through = through;
        s_pv.games0 = s_presents;
        return;
    }
    u32 n = through - s_pv.shown_through;
    if ((s32)n <= 0) {
        s_pv.repeats++;
    } else {
        s_pv.shown++;
        s_pv.dropped += n - 1;
        u64 src = s_pace_ring[(through - 1) & 15];
        if (src != 0 && now > src) {
            u64 l = now - src;
            s_pv.lat_sum += l;
            s_pv.lat_n++;
            if (l > s_pv.lat_max) {
                s_pv.lat_max = l;
            }
        }
        s_pv.shown_through = through;
    }
    if (++s_pv.vblanks < 60) {
        return;
    }
    const u32 us = SYSCLOCK_ARM11 / 1000000u;
    u32 games = s_presents - s_pv.games0;
    u64 gw = s_pace.gpu_wait, vw = s_pace.vb_wait;
    u32 vws = s_pace.vb_waits;
    u32 gpu_n = s_gpu_sum_n;
    u32 gpu_avg = gpu_n ? (u32)(s_gpu_sum_t - s_pv.gpu_sum0) / gpu_n : 0;
    s_pv.gpu_sum0 = s_gpu_sum_t;
    s_gpu_sum_n = 0;
    s_pace.gpu_wait = s_pace.vb_wait = 0; /* render thread's: racy, for the log only */
    s_pace.vb_waits = 0;
    u32 lat_avg = s_pv.lat_n ? (u32)(s_pv.lat_sum / s_pv.lat_n / us) : 0;
    s_pace_pub.vblanks = s_pv.vblanks;
    s_pace_pub.shown = s_pv.shown;
    s_pace_pub.repeats = s_pv.repeats;
    s_pace_pub.dropped = s_pv.dropped;
    s_pace_pub.games = games;
    s_pace_pub.lat_avg_us = lat_avg;
    s_pace_pub.lat_max_us = (u32)(s_pv.lat_max / us);
    PlatWake wg, wr;
    plat_vblank_wake_take(&wg, &wr);
    PLOG_I("pace %d: 60 vblanks: shown %lu repeats %lu dropped %lu | game frames %lu | frame end to screen avg %lu "
           "max %lu us | render waits per vblank: gpu %lu us, vblank %lu us (%lu waits) | gpu avg %lu us | wake g %lu/%lu/%lu r %lu/%lu/%lu", /* game and render thread: avg us / max us / wakes over 1 ms */
           1, (unsigned long)s_pv.shown, (unsigned long)s_pv.repeats, (unsigned long)s_pv.dropped,
           (unsigned long)games, (unsigned long)lat_avg, (unsigned long)(s_pv.lat_max / us),
           (unsigned long)(gw / us / 60u), (unsigned long)(vw / us / 60u), (unsigned long)vws, (unsigned long)gpu_avg,
           (unsigned long)wg.avg_us, (unsigned long)wg.max_us, (unsigned long)wg.late,
           (unsigned long)wr.avg_us, (unsigned long)wr.max_us, (unsigned long)wr.late);
    /* The debug pipeline's own cost, one line per 4 s (4 pace windows; the counters keep adding until it is taken): the
     * game and render threads' time inside the log call (format + queue copy; the stats lines are most of it), the log
     * writer on core 1, socket and SD traffic. The per game frame figure is what the measured frame time carries. */
    static u32 s_dc_windows, s_dc_games;
    s_dc_games += games;
    PlatLogCost lc;
    if (++s_dc_windows >= 4 && plat_log_cost_take(&lc)) {
        PLOG_I("dbgcost: in %lu s: %lu log lines %lu bytes, format on game/render threads %lu us (%lu us per game frame, args copied only) | "
               "log writer wakes %lu busy %lu us, accepts %lu, sends %lu (%lu bytes), sd writes %lu | "
               "formatting at call time would be about %lu us (%lu us per game frame), %lu lines deferred, %lu formatted at call time",
               (unsigned long)s_dc_windows, (unsigned long)lc.lines, (unsigned long)lc.bytes, (unsigned long)lc.format_us,
               (unsigned long)(s_dc_games ? lc.format_us / s_dc_games : 0), (unsigned long)lc.writer_wakes,
               (unsigned long)lc.writer_us, (unsigned long)lc.accepts, (unsigned long)lc.sends,
               (unsigned long)lc.sent_bytes, (unsigned long)lc.sd_writes, (unsigned long)lc.call_time_us,
               (unsigned long)(s_dc_games ? lc.call_time_us / s_dc_games : 0), (unsigned long)lc.deferred,
               (unsigned long)lc.call_time_lines);
        s_dc_windows = s_dc_games = 0;
    }
    u32 keep = s_pv.shown_through;
    u64 gkeep = s_pv.gpu_sum0;
    memset(&s_pv, 0, sizeof(s_pv));
    s_pv.gpu_sum0 = gkeep;
    s_pv.init = 1;
    s_pv.shown_through = keep;
    s_pv.games0 = s_presents;
}

static void c3d_dirty_all(void);
/* gxsubmit's return to citro3d's path. A block capture drops what citro3d had pending (so a block holds only its own
 * setters' words); the dirty flags it dropped are kept here and marked again before citro3d's next frame, which then
 * sends them where it would have. Not citro3d's whole state (its APT restore dirty-all): that rewrote, at the next
 * frame's first flush, registers the runs of words before it had set and the recording thread counts as held (float
 * rows, texture-environment buffer, effect words), and the pictures differed (determ_ab, gor_01: 82 pixels). After a
 * native frame nothing else is owed: its blocks are citro3d's own words for citro3d's state as it is (gxsubmit=2 keeps
 * the register models across records to check that). */
static u32 s_ns_lost;                    /* context flags */
static u8 s_ns_lostrow[C3D_FVUNIF_COUNT]; /* float rows */
static u8 s_ns_lostb, s_ns_lostiv[C3D_IVUNIF_COUNT];
static void c3d_lost_note(void) {
    s_ns_lost |= C3DX_FLAGS & ~(C3DXF_ACTIVE | C3DXF_DRAWUSED | C3DXF_FOGLUT);
    for (u32 i = 0; i < C3D_FVUNIF_COUNT; i++) {
        s_ns_lostrow[i] |= C3D_FVUnifDirty[GPU_VERTEX_SHADER][i];
    }
    s_ns_lostb |= C3D_BoolUnifsDirty[GPU_VERTEX_SHADER];
    for (u32 i = 0; i < C3D_IVUNIF_COUNT; i++) {
        s_ns_lostiv[i] |= C3D_IVUnifDirty[GPU_VERTEX_SHADER][i];
    }
}
static void c3d_dirty_state(void) {
    C3DX_FLAGS |= s_ns_lost;
    s_ns_lost = 0;
    for (u32 i = 0; i < C3D_FVUNIF_COUNT; i++) {
        C3D_FVUnifDirty[GPU_VERTEX_SHADER][i] |= s_ns_lostrow[i] != 0;
        s_ns_lostrow[i] = 0;
    }
    C3D_BoolUnifsDirty[GPU_VERTEX_SHADER] |= s_ns_lostb != 0;
    s_ns_lostb = 0;
    for (u32 i = 0; i < C3D_IVUNIF_COUNT; i++) {
        C3D_IVUnifDirty[GPU_VERTEX_SHADER][i] |= s_ns_lostiv[i] != 0;
        s_ns_lostiv[i] = 0;
    }
}

/* The CPU cleans of a record's GPU-read memory that the whole-heap flush (or gpuclean's store) does not cover. */
static void rec_clean(Record* r) {
    if (!s_gpuclean) {
        for (u32 i = 0; i < r->ndirty; i++) {
            plat_gpu_clean((const void*)r->dirty[i].lo, (u32)(r->dirty[i].hi - r->dirty[i].lo));
            s_dst.fl_bytes += (u32)(r->dirty[i].hi - r->dirty[i].lo);
        }
        s_dst.fl_calls += r->ndirty + 1 + (r->nidx > 0);
        s_dst.fl_ranges += r->ndirty;
        plat_gpu_clean(r->verts, r->nverts * sizeof(PlatGpuVertex));
        s_dst.fl_bytes += r->nverts * (u32)sizeof(PlatGpuVertex);
        if (r->nidx > 0) {
            plat_gpu_clean(r->idx, r->nidx * sizeof(u16));
            s_dst.fl_bytes += r->nidx * 2u;
        }
    } else {
        /* gpuclean: the heap store before C3D_FrameEnd covers what is in the linear heap; the rest is cleaned here */
        for (u32 i = 0; i < r->ndirty; i++) {
            const void* p = (const void*)r->dirty[i].lo;
            u32 n = (u32)(r->dirty[i].hi - r->dirty[i].lo);
            if (!in_linear_heap(p, n)) {
                plat_gpu_clean(p, n);
                s_dst.fl_calls++;
                s_dst.fl_ranges++;
                s_dst.fl_bytes += n;
            }
        }
        if (r->nidx > 0 && !in_linear_heap(r->idx, r->nidx * 2u)) { /* the index arena in QTM (qtmplan) */
            plat_gpu_clean(r->idx, r->nidx * sizeof(u16));
            s_dst.fl_calls++;
            s_dst.fl_bytes += r->nidx * 2u;
        }
    }
    r->ndirty = 0;
    if (s_chunk && !s_ck_tier_linear && r->now > 0) {
        /* gxchunk: the frame list outside linear memory (place=): its one flush. In linear memory C3D_FrameEnd(0)
         * flushes the whole linear heap before the queue runs, which covers it (gpuclean: the heap store). */
        plat_gpu_clean(r->ow, r->now * 4u);
        s_dst.fl_calls++;
        s_dst.fl_bytes += r->now * 4u;
    }
}

/* ---- switch gxsubmit: native frame submit (docs/PORT_3DS_60FPS_PATH.md item 2.4; temporary A/B, see the ledger) ----
 *
 * Needs K (gxone=1, gxchunk=1 or 2). A record whose commands are only those of a steady frame under K (runs of words,
 * clears, the vertex-shader switch flush, the lighting uniforms, the stereo marks of a mono frame, the end; see "Census
 * for gxsubmit" in docs/PORT_3DS_60FPS_PATH.md) is not replayed through citro3d: no C3D_FrameBegin, no setters, no
 * C3D_FrameEnd. Its citro3d-made parts are fixed PICA blocks, copied into a list buffer of the record (two buffers, one
 * per record; linear memory: the CPU writes them every frame and the GPU reads them once, so QTM or VRAM gain nothing,
 * and the whole-heap clean citro3d's C3D_FrameEnd(0) made, or gpuclean's store, covers them as it covers the frame list):
 *  - head: the EFB framebuffer and its viewport, the program's constants, the vertex attributes and buffer (one block
 *    per record: the vertex arena's base) and the rotation rows; written before the record's first citro3d-made part,
 *    where citro3d's lazy update writes them;
 *  - clear: draw_rect_quad's quad, one block per (rect, colour, depth, masks) in a 4-entry cache;
 *  - attributes: the attribute and buffer block, after a clear or a leave of the shader path, as citro3d resends them;
 *  - uniforms: the bool and int words (shader-path switch, lighting) as citro3d's update writes them, from citro3d's own
 *    copy: the setters still run (no GPU work), the dirty flags are consumed here;
 *  - present: present()'s textured quad into the screen target.
 * The blocks are citro3d's own words, captured from its setters with what was pending dropped first (so a block holds
 * only what its setters make), and kept while only such records run: any other record may change citro3d's state, so
 * the blocks are captured again after it. Between the blocks the record's runs of words go into the queue as they are;
 * each block run is a list of its own (citro3d's list end); the present's display transfer comes last. The queue is
 * the port's own (gxCmdQueue_s); its completion callback swaps the top screen (counted by the gfxScreenSwapBuffers wrap
 * for the pace line).
 * Fence: before the submit the render thread waits until libctru's GX queue (citro3d's or this one) is idle and this
 * queue's callback ran (bounded waits; a hung GPU is reset by the game thread's fence timeout, which ends the queue),
 * then publishes seq - 1 as done, as after C3D_FrameBegin. The game thread waits as before in submit's gpu_fence_wait:
 * only to refill record i while the GPU still runs the frame that used it.
 * Other records (copies, CPU-path draws, states, captures, stereo, and the first record after a GPU reset or an APT
 * restore, which must send citro3d's whole state again) take the old path whole; before it, after native frames or block
 * captures, citro3d's whole context is marked dirty (its APT restore hook, as after a GPU reset).
 * gxsubmit=2: every record takes the old path; for the records gxsubmit=1 submits natively the native lists are built
 * beside it, and both word streams go through the register model (pica_model.c), compared at every draw trigger and at
 * every immediate-mode primitive start and end. */
#define NS_QMAX 192u
#define NS_LIST_CAP 20u /* lists of a native frame before its runs are copied (render_record copies past 20 too) */
#define NS_BLK_WORDS 1024u
#define NS_AB_WORDS 256u
#define NS_SCR_WORDS 8192u
#define NS_CLR_N 4u
enum { NSR_OK, NSR_SYNC, NSR_STEREO, NSR_COPY, NSR_DRAW, NSR_STATE, NSR_OTHER, NSR_NOTAIL, NSR_LISTS, NSR_ROOM, NSR_N };
static int s_ns;          /* switch gxsubmit */
static int s_ns_synced;   /* citro3d sent its whole state since the last GPU reset or APT restore */
static int s_ns_bok;      /* the blocks were captured from citro3d's state as it is */
static int s_ns_touched;  /* native frames ran or blocks were captured since citro3d's path last ran */
static gxCmdQueue_s s_nq;
static gxCmdEntry_s s_nq_ent[NS_QMAX];
static u32* s_nb[2];      /* the records' block lists: the upper half of citro3d's command buffer (linear) */
static u32 s_ns_nbw;      /* words of each */
static int s_ns_prev_old; /* the last record took citro3d's path (its lists may use the whole command buffer) */
static u32* s_ns_scr;     /* capture scratch (CPU only) */
typedef struct {
    const u32* w; /* NULL: a memory fill (spgpu), n is its index in s_ns_fill */
    u32 n;
} NsEnt;
typedef struct {
    u32 color, depth; /* the fill values (the colour as the RGBA8 target holds it, the 24-bit depth) */
    int do_color, do_depth;
    u8 *c0, *c1, *d0, *d1; /* the colour and depth rows to fill */
} NsFill;
static NsFill s_ns_fill[NS_QMAX];
static NsEnt s_ns_ent[NS_QMAX]; /* the native frame's lists in queue order */
static u32 s_ns_nent, s_ns_pos, s_ns_ndraw, s_ns_nclear, s_ns_lists;
static volatile int s_ns_swap;
static volatile u32 s_ns_runs, s_ns_dones; /* queue runs started, and finished (the callback ran) */
static volatile u64 s_ns_t_run;
static volatile u32 s_ns_gpu_us;
static volatile u32 s_ns_gpu_frame; /* the queues' run times since the last presented record read them */
static volatile u64 s_ns_t_fin;     /* the tick the last native queue finished */
static volatile int s_dead; /* (defined with the render thread) */
typedef struct {
    u32 key[4];
    u32 n, stamp;
    u32 w[NS_BLK_WORDS / 2];
} NsClr;
static struct {
    u32 head_n[2], ab_n[2], pres_n, stamp;
    u32 head[2][NS_BLK_WORDS], ab[2][NS_AB_WORDS], pres[NS_BLK_WORDS];
    NsClr clr[NS_CLR_N];
} s_nsb;
static struct {
    u32 native, segs, old[NSR_N], caps, dirty_all, n;
} s_nss;
/* gxsubmit=2 */
static NsEnt s_nsv_a[NS_QMAX * 2]; /* the old path's lists, in queue order (plat_gpudump_list_hook) */
static u32 s_nsv_na;
static volatile int s_nsv_on, s_nsv_over;
static PicaModel *s_nsv_ma, *s_nsv_mb;
static struct {
    u32 frames, checks, differ, count, one, over, logged;
} s_nsv;

/* GSP thread: the native frame's queue ran to its end (not called when gpureset_core ends a hung queue). */
static void ns_on_finish(gxCmdQueue_s* q) {
    (void)q;
    u64 tf = svcGetSystemTick();
    if (s_ns_swap) {
        s_ns_swap = 0;
        if (!s_dead) {
            gfxScreenSwapBuffers(GFX_TOP, false); /* as citro3d's onQueueFinish (mono) */
        }
    }
    u32 gu = (u32)((tf - s_ns_t_run) / (SYSCLOCK_ARM11 / 1000000u));
    s_ns_gpu_us = gu;
    __atomic_fetch_add(&s_ns_gpu_frame, gu, __ATOMIC_RELAXED); /* a streamed frame has two queue runs */
    s_ns_t_fin = tf;
    __atomic_store_n(&s_ns_dones, s_ns_runs, __ATOMIC_RELEASE);
}

/* citro3d's words for fn(arg) alone into out (cap words): what citro3d has pending is written to the scratch and
 * dropped first, then the setters run and citro3d's update writes their classes (an immediate draw writes its own
 * words too). A pending fog LUT stays pending (as c3d_capture). ~0u: it does not fit. */
static u32 ns_cap(u32* out, u32 cap, void (*fn)(const void*), const void* arg) {
    c3d_lost_note();
    (void)c3d_capture(s_ns_scr, NS_SCR_WORDS);
    u32 *buf, size, off;
    GPUCMD_GetBuffer(&buf, &size, &off);
    u32 keep = C3DX_FLAGS & C3DXF_FOGLUT;
    C3DX_FLAGS &= ~C3DXF_FOGLUT;
    GPUCMD_SetBuffer(s_ns_scr, NS_SCR_WORDS, 0);
    fn(arg);
    C3Di_UpdateContext();
    u32 n = gpuCmdBufOffset;
    GPUCMD_SetBuffer(buf, size, off);
    C3DX_FLAGS |= keep;
    s_c3d_unif = 1;
    s_ns_touched = 1;
    s_nss.caps++;
    if (n > cap || (n & 1u)) {
        return ~0u;
    }
    memcpy(out, s_ns_scr, n * 4);
    return n;
}

static void ns_bufinfo(const Record* r) {
    static C3D_BufInfo bi;
    BufInfo_Init(&bi);
    BufInfo_Add(&bi, r->verts, sizeof(PlatGpuVertex), 5, 0x43210);
    C3D_SetBufInfo(&bi);
}
/* the setters render_record calls after C3D_FrameBegin (C3D_FrameDrawOn as its two setters) */
static void ns_head_fn(const void* a) {
    C3D_SetFrameBuf(&s_efb->frameBuf);
    C3D_SetViewport(0, 0, s_efb->frameBuf.width, s_efb->frameBuf.height);
    C3D_BindProgram(&s_prog);
    C3D_SetAttrInfo(&s_attr);
    rot_uniforms();
    ns_bufinfo((const Record*)a);
}
/* what a clear or LEAVE_VSH leaves pending: the attributes and the buffer */
static void ns_ab_fn(const void* a) {
    C3D_SetAttrInfo(&s_attr);
    ns_bufinfo((const Record*)a);
}
/* the cull mode is none at a clear and a present (LEAVE_VSH sets it; citro3d's copy is never anything else) */
static void ns_clear_fn(const void* a) {
    const u32* d = (const u32*)a;
    C3D_CullFace(GPU_CULL_NONE);
    draw_rect_quad(NULL, (u16)d[0], (u16)(d[0] >> 16), (u16)d[1], (u16)(d[1] >> 16), d[2], d[3] & 0xFFFFFF,
                   (d[3] >> 24) & 1, (d[3] >> 25) & 1);
}
/* the depth map is the clear's: present() sets none, and in a steady frame the clear's is the one citro3d holds */
static void ns_present_fn(const void* a) {
    (void)a;
    C3D_CullFace(GPU_CULL_NONE);
    C3D_DepthMap(true, -1.0f, 0.0f);
    present_to(s_screen, 1);
}

static int ns_blocks(void) {
    for (int i = 0; i < 2; i++) {
        u32 n = ns_cap(s_nsb.head[i], NS_BLK_WORDS, ns_head_fn, &s_rec[i]);
        if (n == ~0u) {
            return 0;
        }
        s_nsb.head_n[i] = n;
        n = ns_cap(s_nsb.ab[i], NS_AB_WORDS, ns_ab_fn, &s_rec[i]);
        if (n == ~0u) {
            return 0;
        }
        s_nsb.ab_n[i] = n;
    }
    u32 n = ns_cap(s_nsb.pres, NS_BLK_WORDS, ns_present_fn, NULL);
    if (n == ~0u) {
        return 0;
    }
    s_nsb.pres_n = n;
    for (u32 i = 0; i < NS_CLR_N; i++) {
        s_nsb.clr[i].stamp = 0;
    }
    s_ns_bok = 1;
    return 1;
}

static const NsClr* ns_clear_block(const u32* d) {
    NsClr* e = NULL;
    for (u32 i = 0; i < NS_CLR_N; i++) {
        NsClr* c = &s_nsb.clr[i];
        if (c->stamp != 0 && memcmp(c->key, d, 16) == 0) {
            c->stamp = ++s_nsb.stamp;
            return c;
        }
        if (e == NULL || c->stamp < e->stamp) {
            e = c;
        }
    }
    u32 n = ns_cap(e->w, NS_BLK_WORDS / 2, ns_clear_fn, d);
    if (n == ~0u) {
        e->stamp = 0;
        return NULL;
    }
    memcpy(e->key, d, 16);
    e->n = n;
    e->stamp = ++s_nsb.stamp;
    return e;
}

/* citro3d's copy of the bool and int uniforms (and their dirty flags): ns_build runs the setters on it */
typedef struct {
    u16 b;
    bool bd;
    C3D_IVec iv[C3D_IVUNIF_COUNT];
    bool ivd[C3D_IVUNIF_COUNT];
} NsUnif;
static void ns_unif_save(NsUnif* s) {
    s->b = C3D_BoolUnifs[GPU_VERTEX_SHADER];
    s->bd = C3D_BoolUnifsDirty[GPU_VERTEX_SHADER];
    memcpy(s->iv, C3D_IVUnif[GPU_VERTEX_SHADER], sizeof(s->iv));
    memcpy(s->ivd, C3D_IVUnifDirty[GPU_VERTEX_SHADER], sizeof(s->ivd));
}
static void ns_unif_load(const NsUnif* s) {
    C3D_BoolUnifs[GPU_VERTEX_SHADER] = s->b;
    C3D_BoolUnifsDirty[GPU_VERTEX_SHADER] = s->bd;
    memcpy(C3D_IVUnif[GPU_VERTEX_SHADER], s->iv, sizeof(s->iv));
    memcpy(C3D_IVUnifDirty[GPU_VERTEX_SHADER], s->ivd, sizeof(s->ivd));
}

/* The record's commands as gxsubmit sees them: NSR_OK when only a steady frame's kinds are there. */
static int ns_shape(const Record* r) {
    if (r->present && r->st_on && stereo_wanted()) {
        return NSR_STEREO;
    }
    /* the whole record is read: the reason counted is the first of copy, CPU-path draw, state, other, list end */
    u32 lists = 0;
    int why = NSR_OK;
#define NS_WHY(x) (why = why == NSR_OK || (x) < why ? (x) : why)
    for (const u8* p = r->data; p < r->data + r->used;) {
        const CmdHead* h = (const CmdHead*)p;
        const u8* body = p + sizeof(CmdHead);
        p = body + h->size;
        switch (h->type) {
        case CMD_OH_WORDS:
            if (((const OhWords*)body)->tail == 0) {
                NS_WHY(NSR_NOTAIL);
            }
            lists++;
            break;
        case CMD_CLEAR:
        case CMD_OH_FLUSH:
        case CMD_OH_UNIF:
        case CMD_FRAME_END:
        case CMD_SEGMENT_END: break;
        case CMD_OH_MARK:
            if (s_onehop != 1) {
                NS_WHY(NSR_OTHER);
            }
            break; /* a mono frame: the replay does nothing at a mark */
        case CMD_COPY: NS_WHY(NSR_COPY); break;
        case CMD_DRAW: NS_WHY(NSR_DRAW); break;
        case CMD_STATE:
        case CMD_STATE_DELTA: NS_WHY(NSR_STATE); break;
        default: NS_WHY(NSR_OTHER); break;
        }
    }
#undef NS_WHY
    if (why == NSR_OK && 2u * lists + 8u > NS_QMAX - 32u) {
        return NSR_LISTS;
    }
    return why;
}

typedef struct {
    u32* nb;
    u32 idx, seg0;
    int drew, head, ab, vsh, ok;
} NsB;
static void ns_put(NsB* b, const u32* w, u32 n) {
    if (!b->ok || n == 0) {
        return;
    }
    if (s_ns_pos + n + PICA_LIST_END_MAX + 4u > s_ns_nbw) {
        b->ok = 0;
        return;
    }
    memcpy(b->nb + s_ns_pos, w, n * 4);
    s_ns_pos += n;
}
static void ns_ent(NsB* b, const u32* w, u32 n) {
    if (s_ns_nent >= NS_QMAX - 32u) { /* room for texdt's transfers (24 at most) and the display transfer */
        b->ok = 0;
        return;
    }
    s_ns_ent[s_ns_nent++] = (NsEnt){w, n};
}
/* the block words since the last list end become a list (citro3d's split end; the framebuffer flush when it drew) */
static void ns_close(NsB* b);
/* spgpu: a clear of the whole EFB window with colour and depth values the quad would write exactly, as a memory fill
 * (GX_MemoryFill on the GX queue, between two lists) instead of the clear quad's list (a 480 x 800 pixel quad with the
 * colour and depth writes, and its list end). 1: done. 0: the quad stays (a partial clear, a depth the quad would round,
 * no packed D24 EFB). The quad's state words are not needed after it: the draws after a clear send their classes
 * again (oh_after_c3d marks them lost), and the head block that follows carries the framebuffer invalidate. */
static int ns_clear_fill(NsB* b, const u32* d) {
    if (!s_spgpu || !s_efbpack || !s_depth24 || s_vfixed.efb_color == NULL || s_vfixed.efb_depth == NULL) {
        return 0;
    }
    int x = (int)(d[0] & 0xFFFFu), y = (int)(d[0] >> 16), w = (int)(d[1] & 0xFFFFu), h = (int)(d[1] >> 16);
    u32 depth = d[3] & 0xFFFFFFu;
    int cc = (d[3] >> 24) & 1, cd = (d[3] >> 25) & 1;
    if (cd && depth != 0xFFFFFFu && depth != 0) {
        return 0; /* the quad's depth goes through float: only the two ends are exact */
    }
    /* the quad's rectangle, as draw_rect_quad makes it */
    float fx = (float)x, fw = (float)w;
    if (s_wide_pad > 0.0f && x == 0 && w >= 608) {
        fx = -s_wide_pad;
        fw = (float)w + 2.0f * s_wide_pad;
    } else if (x + w > (int)((float)s_clip_y1 / s_nk_x) - EFB_X_OFFSET) {
        int wmax = (int)((float)s_clip_y1 / s_nk_x) - EFB_X_OFFSET - x;
        if (wmax <= 0) {
            return 0;
        }
        w = wmax;
        fw = (float)w;
    }
    float tx, ty, tw, th;
    efb_to_target_rect(fx, (float)y, fw, (float)h, &tx, &ty, &tw, &th);
    /* every column of the shown region, and whole tile rows (8 pixel rows) so that the rows are one run of memory; the
     * columns of the target beyond the region are never shown or sampled */
    if (tx > 0.0f || tx + tw < (float)REGION_W || ty < (float)EFB_WIN_Y0 || ty + th > (float)EFB_WIN_Y1 ||
        ty != (float)(int)ty || th != (float)(int)th || ((int)ty & 7) != 0 || ((int)th & 7) != 0 || th < 8.0f) {
        return 0;
    }
    if (!cc && !cd) {
        return 1; /* writes nothing */
    }
    if (!b->ok || s_ns_nent >= NS_QMAX - 32u) {
        return 0;
    }
    /* viewport rows [ty, ty + th) are memory rows [TARGET_H - ty - th, TARGET_H - ty); the packed targets hold the rows
     * [s_win_m0, s_win_m0 + s_win_rows) from their base (efb_pack_create) */
    u32 mr0 = (u32)TARGET_H - (u32)(ty + th), mr1 = (u32)TARGET_H - (u32)ty;
    if (mr0 < s_win_m0 || mr1 > s_win_m0 + s_win_rows) {
        return 0;
    }
    ns_close(b); /* what the record put before the clear is a list of its own, with the framebuffer flush when it drew */
    if (!b->ok) {
        return 1;
    }
    const u32 crow = (u32)TARGET_W * 4u, drow = (u32)TARGET_W * 3u;
    NsFill* f = &s_ns_fill[s_ns_nent];
    f->do_color = cc;
    f->do_depth = cd;
    f->color = __builtin_bswap32(d[2]); /* the clear colour is 0xAABBGGRR, an RGBA8 pixel holds R in the top byte */
    f->depth = depth;
    f->c0 = (u8*)s_vfixed.efb_color + (mr0 - s_win_m0) * crow;
    f->c1 = (u8*)s_vfixed.efb_color + (mr1 - s_win_m0) * crow;
    f->d0 = (u8*)s_vfixed.efb_depth + (mr0 - s_win_m0) * drow;
    f->d1 = (u8*)s_vfixed.efb_depth + (mr1 - s_win_m0) * drow;
    s_ns_ent[s_ns_nent] = (NsEnt){NULL, s_ns_nent};
    s_ns_nent++;
    return 1;
}
static void ns_close(NsB* b) {
    if (!b->ok || s_ns_pos == b->seg0) {
        return;
    }
    s_ns_pos += pica_enc_list_end(b->nb + s_ns_pos, s_ns_pos - b->seg0, b->drew);
    ns_ent(b, b->nb + b->seg0, s_ns_pos - b->seg0);
    s_ns_pos = (s_ns_pos + 3u) & ~3u;
    b->seg0 = s_ns_pos;
    b->drew = 0;
}
/* gxonelist: the framebuffer flush, invalidate and early-depth clear of a list end, without the list end (FINALIZE) */
static void ns_fbflush(NsB* b) {
    u32 w[6], *p = w;
    p = enc_write(p, 0x111, 1); /* GPUREG_FRAMEBUFFER_FLUSH */
    p = enc_write(p, 0x110, 1); /* GPUREG_FRAMEBUFFER_INVALIDATE */
    p = enc_write(p, 0x063, 1); /* GPUREG_EARLYDEPTH_CLEAR */
    ns_put(b, w, (u32)(p - w));
    b->drew = 0;
}
/* where citro3d's update would run: what is pending goes out (head, attributes, the uniform words) */
static void ns_flushpt(NsB* b) {
    if (b->head) {
        ns_put(b, s_nsb.head[b->idx], s_nsb.head_n[b->idx]);
        b->head = 0;
    }
    if (b->ab) {
        ns_put(b, s_nsb.ab[b->idx], s_nsb.ab_n[b->idx]);
        b->ab = 0;
    }
    u32 w[2 + 2 * C3D_IVUNIF_COUNT], *p = w;
    for (u32 i = 0; i < C3D_IVUNIF_COUNT; i++) { /* C3D_UpdateUniforms: the int uniforms, then the bools */
        if (C3D_IVUnifDirty[GPU_VERTEX_SHADER][i]) {
            p = enc_write(p, GPUREG_VSH_INTUNIFORM_I0 + i, C3D_IVUnif[GPU_VERTEX_SHADER][i]);
            C3D_IVUnifDirty[GPU_VERTEX_SHADER][i] = false;
        }
    }
    if (C3D_BoolUnifsDirty[GPU_VERTEX_SHADER]) {
        p = enc_write(p, GPUREG_VSH_BOOLUNIFORM, 0x7FFF0000u | C3D_BoolUnifs[GPU_VERTEX_SHADER]);
        C3D_BoolUnifsDirty[GPU_VERTEX_SHADER] = false;
    }
    ns_put(b, w, (u32)(p - w));
}

/* Render thread: the record's native lists into s_ns_ent (block words in s_nb[idx]), mirroring render_record's citro3d
 * calls for the kinds ns_shape allows. 0: no room (the record takes the old path). */
/* The commands in [from, to) (a command boundary at both ends) into the block lists and entries; gpukick calls it for
 * each piece of a record with the same NsB. */
static void ns_cmds(NsB* bp, const u8* from, const u8* to) {
    NsB b = *bp;
    for (const u8* p = from; p < to && b.ok;) {
        const CmdHead* h = (const CmdHead*)p;
        const u8* body = p + sizeof(CmdHead);
        p = body + h->size;
        switch (h->type) {
        case CMD_OH_WORDS: {
            const OhWords* c = (const OhWords*)body;
            if (s_onelist && c->nc == 0) {
                /* gxonelist: the run's words go behind the block words, no list end between (the tail is not copied) */
                ns_put(&b, c->w, c->n);
                b.drew |= c->draws != 0;
            } else if (s_ns_nent + 2u > NS_LIST_CAP) {
                /* as render_record past 20 GX entries: the run is copied into the open list (a run with gxcall calls
                 * is not: its continuations point into the frame list) */
                if (c->nc != 0) {
                    b.ok = 0;
                    break;
                }
                ns_put(&b, c->w, c->n);
                b.drew |= c->draws != 0;
            } else {
                ns_close(&b);
                ns_ent(&b, c->w, c->n + c->tail);
            }
            s_ns_ndraw += c->draws;
            s_orst.chunks++;
            s_orst.words += c->n;
            break;
        }
        case CMD_OH_FLUSH:
            if (!b.vsh) {
                b.vsh = 1;
                C3D_BoolUnifSet(GPU_VERTEX_SHADER, s_uloc_vsh, true);
            }
            ns_flushpt(&b);
            break;
        case CMD_OH_UNIF: oh_apply_unif(((const OhUnif*)body)->lit, ((const OhUnif*)body)->lcount); break;
        case CMD_CLEAR: {
            if (b.vsh) { /* LEAVE_VSH */
                b.vsh = 0;
                C3D_BoolUnifSet(GPU_VERTEX_SHADER, s_uloc_vsh, false);
                b.ab = 1;
            }
            if (ns_clear_fill(&b, (const u32*)body)) {
                s_ns_nclear++;
                s_spg.fills++;
                break;
            }
            s_spg.quads++;
            ns_flushpt(&b);
            if (s_onelist && b.drew) {
                ns_fbflush(&b); /* what the list end before the clear wrote */
            }
            const NsClr* c = ns_clear_block((const u32*)body);
            if (c == NULL) {
                b.ok = 0;
                break;
            }
            ns_put(&b, c->w, c->n);
            b.drew |= c->n != 0;
            b.ab = 1; /* render_record sets the attributes and the buffer again after a clear */
            s_ns_nclear++;
            break;
        }
        default: break; /* CMD_OH_MARK (mono), the end */
        }
    }
    *bp = b;
}
/* The end of a record's commands: the vertex-shader switch left, the present's blocks, the last list. */
static void ns_tail(const Record* r, NsB* bp) {
    NsB b = *bp;
    if (b.vsh) {
        b.vsh = 0;
        C3D_BoolUnifSet(GPU_VERTEX_SHADER, s_uloc_vsh, false);
        b.ab = 1;
    }
    if (r->present) {
        ns_flushpt(&b);
        if (s_onelist && b.drew) {
            ns_fbflush(&b); /* the present's quad reads the EFB: flushed first, as the list end before it did */
        }
        ns_put(&b, s_nsb.pres, s_nsb.pres_n);
        b.drew = 1;
    }
    /* a record without a present ends as C3D_FrameEnd's split does: what is pending stays pending */
    ns_close(&b);
    *bp = b;
}
static int ns_build(Record* r, int idx) {
    if (!s_ns_bok && !ns_blocks()) {
        PLOG_W("gxsubmit: a fixed block does not fit its buffer: off");
        s_ns = 0;
        return 0;
    }
    NsB b = {s_nb[idx], (u32)idx, 0, 0, 1, 0, 0, 1};
    s_ns_pos = 0;
    s_ns_nent = 0;
    s_ns_ndraw = s_ns_nclear = 0;
    C3D_BoolUnifSet(GPU_VERTEX_SHADER, s_uloc_vsh, false);
    ns_cmds(&b, r->data, r->data + r->used);
    ns_tail(r, &b);
    return b.ok;
}

/* Render thread: libctru's GX queue (citro3d's or this one: one runs at a time) ran to its end and this queue's
 * callback made its swap. Each wait is bounded; a hung GPU is reset by the game thread's fence timeout, which ends the
 * queue. 0: a GPU reset came (applied here; the record takes the old path, which sends citro3d's whole state). */
static int ns_wait_gpu(void) {
    while (!gxCmdQueueWait(NULL, SYSCLOCK_ARM11 / 10)) { /* the timeout is in ticks (libctru adds it to the tick) */
        if (gpu_reset_pending()) {
            break;
        }
    }
    dead_park(); /* before the native frame binds its own queue again */
    u32 runs = __atomic_load_n(&s_ns_runs, __ATOMIC_ACQUIRE);
    u64 t0 = svcGetSystemTick();
    while (__atomic_load_n(&s_ns_dones, __ATOMIC_ACQUIRE) != runs && !gpu_reset_pending() &&
           svcGetSystemTick() - t0 < SYSCLOCK_ARM11 / 20) {
        svcSleepThread(100000LL); /* the callback runs right after the queue's running flag drops */
    }
    if (gpu_reset_pending()) {
        gpu_reset_apply();
        return 0;
    }
    return 1;
}

/* A GX transfer on citro3d's queue, waited for with a limit (C3D_Sync* ends in gspWaitForPPF, which a GPU reset cannot
 * end). Waits for the queue, runs the transfer, polls until it is done or a GPU reset is pending (the game thread's
 * fence timeout resets a hung GPU, which ends the queue wait). The normal path is one wait call, as C3D_Sync*. 0: reset. */
int plat_gpu_xfer_sync(int copy, u32* in, u32 indim, u32* out, u32 outdim, u32 size, u32 flags) {
    gxCmdQueue_s* q = (gxCmdQueue_s*)(void*)__C3D_Context;
    while (!gxCmdQueueWait(q, SYSCLOCK_ARM11 / 10)) { /* ticks, as in ns_wait_gpu */
        if (gpu_reset_pending()) {
            return 0;
        }
    }
    gxCmdQueueClear(q);
    if (copy) {
        GX_TextureCopy(in, indim, out, outdim, size, flags);
    } else {
        GX_DisplayTransfer(in, indim, out, outdim, flags);
    }
    gxCmdQueueRun(q);
    while (!gxCmdQueueWait(q, SYSCLOCK_ARM11 / 10)) {
        if (gpu_reset_pending()) {
            return 0;
        }
    }
    return 1;
}

static void ns_hl_begin(const Record* r) {
    if (!s_hl_n) {
        return;
    }
    hl_epoch_done();
    s_hl_stat_frames++;
    s_hl_q = &s_nq;
    s_hl_part = 0;
    s_hl_frame = r->frame;
    s_hl_seq = r->seq;
    s_hl_scan = s_hl_draws = s_hl_first = s_hl_chunk = s_hl_exh = 0;
    memset(&s_gp_acc, 0, sizeof(s_gp_acc));
    memset((void*)s_gp_ent_w, 0, sizeof(s_gp_ent_w));
    __atomic_store_n(&s_hl_epoch, s_hl_epoch + 1, __ATOMIC_RELEASE);
}
static void ns_hl_push(u32 entry, const u32* w, u32 n, int final) {
    if (!s_hl_n) {
        return;
    }
    if (entry < 64) {
        s_gp_ent_w[entry] = n; /* words of the list: gpuprof's small / big split of the entries */
    }
    u32 used, first = s_hl_draws;
    s_hl_draws += hl_triggers(w, n, &used);
    hl_push(entry, first, s_hl_draws - 1, final);
    s_hl_first = s_hl_draws;
    s_hl_stat_present += final;
}

/* Render thread: the record as a native frame (tw: the tick render_record started waiting at). 0: it takes the old path
 * (no room, or a GPU reset came while waiting); citro3d's uniform copy is as before then. */
static int ns_frame(Record* r, u64 tw) {
    int idx = r == &s_rec[1];
    int prev_old = s_ns_prev_old;
    if (s_ns_prev_old) {
        /* citro3d's lists of the last record may reach into the block lists' half of its buffer */
        RPHASE(1);
        if (!ns_wait_gpu()) {
            s_nss.old[NSR_SYNC]++;
            return 0;
        }
    }
    NsUnif keep;
    ns_unif_save(&keep);
    if (!ns_build(r, idx)) {
        ns_unif_load(&keep);
        s_nss.old[NSR_ROOM]++;
        return 0;
    }
    RPHASE(1);
    if (!ns_wait_gpu()) {
        ns_unif_load(&keep);
        s_nss.old[NSR_SYNC]++;
        return 0;
    }
    /* the cleans after the wait, as citro3d's path makes them (after C3D_FrameBegin's wait) */
    rec_clean(r);
    u64 tcl = svcGetSystemTick();
    if (s_gpuclean) {
        svcStoreProcessDataCache(CUR_PROCESS_HANDLE, __ctru_linear_heap, __ctru_linear_heap_size);
        s_clean_ticks += svcGetSystemTick() - tcl;
        s_clean_n++;
    } else {
        svcFlushProcessDataCache(CUR_PROCESS_HANDLE, __ctru_linear_heap, __ctru_linear_heap_size);
        s_clean_ticks += svcGetSystemTick() - tcl;
        s_clean_n++;
    }
    u32 flush_ticks = (u32)(svcGetSystemTick() - tcl);
    gpu_done_publish(r->seq - 1);
    dt_reap();
    u64 tg = svcGetSystemTick();
    s_pace.gpu_wait += tg - tw;
    if (s_sync_all) {
        C3D_FrameSync();
        s_pace.vb_wait += svcGetSystemTick() - tg;
    }
    RPHASE(2);
    s_begin_wait_acc += svcGetSystemTick() - tw;
    s_begin_records++;
    /* Stop first, as C3D_FrameBegin does for its queue: libctru keeps the last run queue as its current one after it
     * finished, and an entry added to the current queue starts it at once (before the pacing wait, and its callback
     * could swap before the display transfer is in the queue). Not running here: Stop only forgets it. */
    gxCmdQueueStop(&s_nq);
    gxCmdQueueClear(&s_nq);
    GX_BindQueue(&s_nq);
    dt_issue(r->seq); /* texdt: before the record's lists, as after C3D_FrameBegin */
    ns_hl_begin(r);
    for (u32 i = 0; i < s_ns_nent; i++) {
        u32 e = s_nq.numEntries;
        if (s_ns_ent[i].w == NULL) { /* spgpu: the EFB clear as a memory fill (the colour engine and the depth engine) */
            const NsFill* f = &s_ns_fill[s_ns_ent[i].n];
            u32 *c0 = (u32*)f->c0, *c1 = (u32*)f->c1, *d0 = (u32*)f->d0, *d1 = (u32*)f->d1;
            const u16 ctl_c = GX_FILL_TRIGGER | GX_FILL_32BIT_DEPTH, ctl_d = GX_FILL_TRIGGER | GX_FILL_24BIT_DEPTH;
            if (f->do_color && f->do_depth) {
                GX_MemoryFill(c0, f->color, c1, ctl_c, d0, f->depth, d1, ctl_d);
            } else if (f->do_color) {
                GX_MemoryFill(c0, f->color, c1, ctl_c, NULL, 0, NULL, 0);
            } else {
                GX_MemoryFill(d0, f->depth, d1, ctl_d, NULL, 0, NULL, 0);
            }
            continue;
        }
        GX_ProcessCommandList((u32*)s_ns_ent[i].w, s_ns_ent[i].n * 4u, 0); /* cleaned above with the heap */
        ns_hl_push(e, s_ns_ent[i].w, s_ns_ent[i].n, i + 1 == s_ns_nent);
    }
    plat_gpudump_record_list(r->seq, r->frame, s_nb[idx], s_ns_pos, r->verts, r->nverts * (u32)sizeof(PlatGpuVertex),
                             r->idx, r->nidx * 2u);
    RPHASE(7);
    if (r->present) {
        pace_before_present(r);
        C3D_FrameBufTransfer(&s_screen->frameBuf, GFX_TOP, GFX_LEFT, s_screen->transferFlags);
        s_ns_swap = 1;
        if (s_flkeye) {
            fk_queue(r->seq, 0); /* flkeye: the picture's downscale as the queue's next entry (never waited for here) */
        }
    }
    GX_BindQueue((gxCmdQueue_s*)(void*)__C3D_Context);
    if (s_nq.numEntries != 0) {
        u64 tr = svcGetSystemTick();
        u64 tfin = s_ns_t_fin;
        s_ns_t_run = tr;
        if (!prev_old && tfin != 0 && tr > tfin) { /* the GPU idle time between the last queue and this one */
            const u32 us = SYSCLOCK_ARM11 / 1000000u;
            s_nsi.idle += (u32)((tr - tfin) / us);
            s_nsi.late += tw > tfin ? (u32)((tw - tfin) / us) : 0; /* the record came after the GPU had finished */
            s_nsi.flush += flush_ticks / us;
            s_ns_idle_last = (u32)((tr - tfin) / us);
            s_ns_late_last = tw > tfin ? (u32)((tw - tfin) / us) : 0;
            s_ns_flush_last = flush_ticks / us;
        }
        s_nsi.ents += s_nq.numEntries;
        s_nsi.runs++;
        __atomic_store_n(&s_ns_runs, s_ns_runs + 1, __ATOMIC_RELEASE);
        gxCmdQueueRun(&s_nq);
    } else {
        s_ns_swap = 0;
    }
    s_ns_touched = 1;
    s_ns_prev_old = 0;
    s_ns_lists += s_nq.numEntries;
    if (r->present) {
        s_nss.native++;
    } else {
        s_nss.segs++;
    }
    plat_vt_frame_native(); /* no C3D_FrameEnd follows a native record: the texture tier's frame step runs here */
    return 1;
}

/* ---- switch gpukick: the early GPU submit of a native record (temporary A/B, removed after the console test) ----
 *
 * Without it a record goes to the render thread when the frame is decoded; its command list reaches the GPU only then. The
 * GPU sits idle while gxback decodes ("GPU idle before the run, record late" of the gxthread line) and the frame end waits
 * for gxback. With gpukick=N the record writer (gxback) hands the record over in pieces while it goes on writing:
 *  - Writer (kick_check, at a draw's start, from oh_need_room): when the frame-list words written since the last piece reach
 *    the policy's size, the open run is closed (oh_close: a CMD_OH_WORDS, its own command list with its list end, as any run
 *    that ends at a clear or a flush), the dirty stream ranges are put into the record, and the byte position of the record's
 *    commands is published (kick_used, release) with the counts of the arenas. The render thread is woken.
 *  - Render thread (kick_handle): the first piece starts the native frame as ns_frame does before its lists (waits for the
 *    GPU to finish the record before, publishes it as done, clears and binds the port's GX queue), then each piece builds the
 *    block lists and entries of its commands (ns_cmds, the same code as ns_build), cleans what the writer wrote since the
 *    last piece (the arenas' new range, the new dirty ranges, then the heap as ns_frame does), adds its entries to the queue and
 *    runs it (the first piece) or lets the queue go on (an entry added to a running queue starts at once: libctru). Each list
 *    ends with the framebuffer flush as before, the GPU state carries over from list to list: no state is sent again.
 *  - The record's end (submit, in render_record) is the last piece: the rest of the commands, the present's blocks, the
 *    display transfer and the swap flag. The frame-end fence is as before: the next record's start waits for the queue (ns_wait_gpu)
 *    and publishes this record's seq - 1 as done, so the arenas are reused only after the GPU finished the frame.
 * A piece is never taken back, and the writer cannot know that no command a native frame lacks (a copy, a state, a capture)
 * follows. When the record's end shows one (ns_shape), ns_stream_replay lets the GPU finish and the normal path draws the record
 * again whole from its start: that is exact because a piece is only handed over after the record holds a clear of the whole EFB
 * (colour and depth; clr_full), and costs the early draws twice on the GPU (a capture shows only when a block is new). The
 * render thread declines a record at its first piece (not synced, APT hold, GPU reset, no room): nothing was sent then, and the
 * record goes the normal way whole.
 * The policy (gpukick=N): 1 first piece at 1536 words (6 KB), each next piece as large as twice what was handed over; 2 as 1, first
 * piece 4096; 3 pieces of 6144 words; 4 pieces of 3072 words; 5 as 1, first piece 512. At most 6 pieces a record.
 * Needs gxsubmit=1 (native frames), gxchunk, a threaded renderer; off with texdt, gpuhangloc, flkeye, gxonelist, gxcall. */
static u32 s_kick_first = 1536, s_kick_fixed, s_kick_max = 6;
static volatile u32 s_kick_pend;  /* seq of the record with a piece waiting for the render thread (0: none) */
static volatile int s_kick_idx;   /* its index in s_rec */

/* Record writer. */
static __attribute__((noinline)) void kick_check(Record* r) {
    if (r->kick_decl || r->kick_n >= s_kick_max) {
        return;
    }
    const u32 got = r->kick_words;
    const u32 need = s_kick_fixed ? s_kick_fixed : (got * 2u > s_kick_first ? got * 2u : s_kick_first);
    if (r->now - got < need) {
        return;
    }
    if (!r->kick_commit) {
        if (r->nn || r->st_on || s_dt_on || s_hl_n || s_flkeye || s_sync_all || s_call || s_onelist || !s_chunk || s_ns != 1 ||
            !s_threaded || !s_gpu_fence) {
            r->kick_decl = 1; /* this record stays whole (a command a native frame lacks, 3D on, or a switch that needs the old way) */
            return;
        }
        if (!r->clr_full) {
            return; /* not before the record's full clear (a record that goes on from a segment is not drawn twice) */
        }
    }
    oh_close(); /* the open run becomes a list of its own */
    r = oh_rec();
    if (!r->kick_commit) {
        r->kick_commit = 1;
        r->kseq = s_submit_seq + 1; /* the seq submit gives it */
    }
    stream_take_dirty(r); /* kick_commit: the ranges are added to the record's */
    r->kick_nv = r->nverts;
    r->kick_ni = r->nidx;
    r->kick_nd = r->ndirty;
    r->kick_now = r->now;
    r->kick_words = r->now;
    r->kick_n++;
    s_kst.req++;
    __atomic_store_n(&r->kick_used, r->used, __ATOMIC_RELEASE);
    __atomic_store_n(&s_kick_idx, r == &s_rec[1], __ATOMIC_RELAXED);
    if (s_kick == 6 || s_kick == 7) {
        return; /* debug: the writer cuts and commits but the render thread is not woken (the pieces go out with the record's end) */
    }
    __atomic_store_n(&s_kick_pend, r->kseq, __ATOMIC_RELEASE);
    LightEvent_Signal(&s_submit);
}

/* Render thread: the state of the record being streamed. */
typedef struct {
    int active, failed, running;
    Record* r;
    const u8* p; /* the next command */
    NsB b;
    u32 cv, ci, cd, cw; /* arena vertices, indices, dirty ranges and frame-list words cleaned so far */
    u32 ei;             /* entries of s_ns_ent handed to the queue */
    u32 flush_ticks;    /* the first piece's heap flush (the part of the idle time before the run) */
    u32 reset;          /* s_reset_seen at the start */
    int prev_old;
    u64 tw;
} SkState;
static SkState s_sk;

/* the cleans of rec_clean, for what was written since the last piece */
static void rec_clean_part(Record* r, u32 nv, u32 ni, u32 nd, u32 nw) {
    SkState* k = &s_sk;
    if (nd < k->cd) {
        nd = k->cd;
    }
    if (!s_gpuclean) {
        for (u32 i = k->cd; i < nd; i++) {
            plat_gpu_clean((const void*)r->dirty[i].lo, (u32)(r->dirty[i].hi - r->dirty[i].lo));
            s_dst.fl_bytes += (u32)(r->dirty[i].hi - r->dirty[i].lo);
        }
        s_dst.fl_calls += nd - k->cd + (nv > k->cv) + (ni > k->ci);
        s_dst.fl_ranges += nd - k->cd;
        if (nv > k->cv) {
            plat_gpu_clean(r->verts + k->cv, (nv - k->cv) * sizeof(PlatGpuVertex));
            s_dst.fl_bytes += (nv - k->cv) * (u32)sizeof(PlatGpuVertex);
        }
        if (ni > k->ci) {
            plat_gpu_clean(r->idx + k->ci, (ni - k->ci) * sizeof(u16));
            s_dst.fl_bytes += (ni - k->ci) * 2u;
        }
    } else {
        for (u32 i = k->cd; i < nd; i++) {
            const void* p = (const void*)r->dirty[i].lo;
            u32 n = (u32)(r->dirty[i].hi - r->dirty[i].lo);
            if (!in_linear_heap(p, n)) {
                plat_gpu_clean(p, n);
                s_dst.fl_calls++;
                s_dst.fl_ranges++;
                s_dst.fl_bytes += n;
            }
        }
        if (ni > k->ci && !in_linear_heap(r->idx + k->ci, (ni - k->ci) * 2u)) {
            plat_gpu_clean(r->idx + k->ci, (ni - k->ci) * sizeof(u16));
            s_dst.fl_calls++;
            s_dst.fl_bytes += (ni - k->ci) * 2u;
        }
    }
    if (s_chunk && !s_ck_tier_linear && nw > k->cw) {
        plat_gpu_clean(r->ow + k->cw, (nw - k->cw) * 4u);
        s_dst.fl_calls++;
        s_dst.fl_bytes += (nw - k->cw) * 4u;
    }
    if (nv > k->cv) {
        k->cv = nv;
    }
    if (ni > k->ci) {
        k->ci = ni;
    }
    k->cd = nd;
    if (nw > k->cw) {
        k->cw = nw;
    }
}

/* Render thread: the first piece. As ns_frame up to the first list: 0 (nothing was done that the normal way would not redo)
 * when it cannot be a native frame now. */
static int ns_stream_start(Record* r, u64 tw) {
    SkState* k = &s_sk;
    memset(k, 0, sizeof(*k));
    if (!s_ns_synced || __atomic_load_n(&s_apt_hold, __ATOMIC_ACQUIRE) || s_dead || gpu_reset_pending() ||
        __atomic_load_n(&plat_gpu_closed, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    const int idx = r == &s_rec[1];
    s_rseq = r->kseq;
    s_render_rec = r;
    vunif_reset();
    reap_targets();
    NsUnif keep;
    ns_unif_save(&keep);
    k->prev_old = s_ns_prev_old;
    if (k->prev_old) {
        RPHASE(1);
        if (!ns_wait_gpu()) {
            s_nss.old[NSR_SYNC]++;
            return 0;
        }
    }
    if (!s_ns_bok && !ns_blocks()) {
        ns_unif_load(&keep);
        return 0;
    }
    k->b = (NsB){s_nb[idx], (u32)idx, 0, 0, 1, 0, 0, 1};
    s_ns_pos = 0;
    s_ns_nent = 0;
    s_ns_ndraw = s_ns_nclear = 0;
    C3D_BoolUnifSet(GPU_VERTEX_SHADER, s_uloc_vsh, false);
    RPHASE(1);
    if (!ns_wait_gpu()) {
        ns_unif_load(&keep);
        s_nss.old[NSR_SYNC]++;
        return 0;
    }
    gpu_done_publish(r->kseq - 1);
    dt_reap();
    const u64 tg = svcGetSystemTick();
    s_pace.gpu_wait += tg - tw;
    RPHASE(2);
    s_begin_wait_acc += tg - tw;
    s_begin_records++;
    gxCmdQueueStop(&s_nq);
    gxCmdQueueClear(&s_nq);
    k->p = r->data;
    k->reset = s_reset_seen;
    k->tw = tw;
    k->active = 1;
    k->r = r;
    s_kst.started++;
    return 1;
}

/* Render thread: the commands up to `to` (all of the record's when `last`) become entries; the writer's data they use is
 * cleaned; the entries go into the queue, which runs them at once. */
static void ns_stream_run(Record* r, const u8* to, u32 nv, u32 ni, u32 nd, u32 nw, int last) {
    SkState* k = &s_sk;
    NsB* b = &k->b;
    const u32 us = SYSCLOCK_ARM11 / 1000000u;
    if (!k->failed) {
        ns_cmds(b, k->p, to);
        k->p = to;
        if (last) {
            ns_tail(r, b);
        }
        if (!b->ok) {
            k->failed = 1; /* no room: the rest of the record is not drawn (cannot happen with the entry and block limits) */
            s_kst.failed++;
            s_nss.old[NSR_ROOM]++;
        }
    }
    /* what the GPU reads: the writer's new data, then the heap (the block lists above are in it) */
    RPHASE(3);
    rec_clean_part(r, nv, ni, nd, nw);
    const u64 tcl = svcGetSystemTick();
    if (s_gpuclean) {
        svcStoreProcessDataCache(CUR_PROCESS_HANDLE, __ctru_linear_heap, __ctru_linear_heap_size);
    } else {
        svcFlushProcessDataCache(CUR_PROCESS_HANDLE, __ctru_linear_heap, __ctru_linear_heap_size);
    }
    const u32 dflush = (u32)(svcGetSystemTick() - tcl);
    s_clean_ticks += dflush;
    s_clean_n++;
    if (!k->running) {
        k->flush_ticks = dflush;
    } else {
        s_kst.flush_us += dflush / us;
    }
    RPHASE(7);
    const u32 n0 = s_nq.numEntries;
    /* a restart: the queue has run everything it had (the GPU waited for this piece); the entry added below starts it */
    const int restart = k->running && *(volatile u16*)&s_nq.lastEntry == n0 && k->ei < s_ns_nent;
    if (restart) {
        const u64 now = svcGetSystemTick();
        const u64 tfin = s_ns_t_fin;
        const u32 gap = tfin != 0 && now > tfin ? (u32)((now - tfin) / us) : 0;
        s_nsi.idle += gap; /* the idle time counted as before the run: mid-frame gaps are part of it */
        s_kst.gap_us += gap;
        s_kst.restarts++;
        s_ns_t_run = now;
        s_nsi.runs++;
        __atomic_store_n(&s_ns_runs, s_ns_runs + 1, __ATOMIC_RELEASE);
    }
    GX_BindQueue(&s_nq);
    for (; k->ei < s_ns_nent; k->ei++) {
        const u32 i = k->ei;
        if (s_ns_ent[i].w == NULL) { /* spgpu: the EFB clear as a memory fill */
            const NsFill* f = &s_ns_fill[s_ns_ent[i].n];
            u32 *c0 = (u32*)f->c0, *c1 = (u32*)f->c1, *d0 = (u32*)f->d0, *d1 = (u32*)f->d1;
            const u16 ctl_c = GX_FILL_TRIGGER | GX_FILL_32BIT_DEPTH, ctl_d = GX_FILL_TRIGGER | GX_FILL_24BIT_DEPTH;
            if (f->do_color && f->do_depth) {
                GX_MemoryFill(c0, f->color, c1, ctl_c, d0, f->depth, d1, ctl_d);
            } else if (f->do_color) {
                GX_MemoryFill(c0, f->color, c1, ctl_c, NULL, 0, NULL, 0);
            } else {
                GX_MemoryFill(d0, f->depth, d1, ctl_d, NULL, 0, NULL, 0);
            }
            continue;
        }
        GX_ProcessCommandList((u32*)s_ns_ent[i].w, s_ns_ent[i].n * 4u, 0); /* cleaned above with the heap */
    }
    if (last) {
        plat_gpudump_record_list(r->seq, r->frame, s_nb[r == &s_rec[1]], s_ns_pos, r->verts, r->nverts * (u32)sizeof(PlatGpuVertex),
                                 r->idx, r->nidx * 2u);
        RPHASE(7);
        if (r->present && !k->failed) {
            pace_before_present(r);
            C3D_FrameBufTransfer(&s_screen->frameBuf, GFX_TOP, GFX_LEFT, s_screen->transferFlags);
            s_ns_swap = 1; /* after the transfer is queued: the finish callback swaps only when this is set */
        }
    }
    GX_BindQueue((gxCmdQueue_s*)(void*)__C3D_Context);
    if (!k->running) {
        if (s_nq.numEntries != 0) {
            const u64 tr = svcGetSystemTick();
            const u64 tfin = s_ns_t_fin;
            s_ns_t_run = tr;
            if (!k->prev_old && tfin != 0 && tr > tfin) { /* the GPU idle time between the last queue and this one */
                s_nsi.idle += (u32)((tr - tfin) / us);
                s_nsi.late += k->tw > tfin ? (u32)((k->tw - tfin) / us) : 0; /* the first piece came after the GPU had finished */
                s_nsi.flush += k->flush_ticks / us;
                s_ns_idle_last = (u32)((tr - tfin) / us);
                s_ns_late_last = k->tw > tfin ? (u32)((k->tw - tfin) / us) : 0;
                s_ns_flush_last = k->flush_ticks / us;
            }
            s_nsi.runs++;
            __atomic_store_n(&s_ns_runs, s_ns_runs + 1, __ATOMIC_RELEASE);
            gxCmdQueueRun(&s_nq);
            k->running = 1;
        } else if (last) {
            s_ns_swap = 0;
        }
    }
    s_nsi.ents += s_nq.numEntries - n0;
}

/* Render thread: a piece of the record the writer is still writing. */
static void kick_handle(void) {
    const u32 seq = __atomic_exchange_n(&s_kick_pend, 0, __ATOMIC_ACQ_REL);
    if (seq == 0) {
        return;
    }
    Record* r = &s_rec[__atomic_load_n(&s_kick_idx, __ATOMIC_RELAXED)];
    if (r->kseq != seq || r->kick_final || r->kick_decl) {
        return; /* a request for a record that ended or is declined */
    }
    const u64 tw = svcGetSystemTick();
    const u32 used = __atomic_load_n(&r->kick_used, __ATOMIC_ACQUIRE);
    if (!s_sk.active) {
        if (!ns_stream_start(r, tw)) {
            s_kst.declined++;
            __atomic_store_n(&r->kick_decl, 1, __ATOMIC_RELEASE);
            return;
        }
    } else if (s_sk.r != r) {
        return; /* (the earlier stream was never finished: its record's end clears it) */
    }
    if (used > r->used || used == 0) {
        return;
    }
    ns_stream_run(r, r->data + used, r->kick_nv, r->kick_ni, r->kick_nd, r->kick_now, 0);
    s_kst.pieces++;
}

/* Render thread: a streamed record that is not replayed (APT hold, exit, a GPU reset): what went out stays, the rest is dropped. */
static void ns_stream_abort(Record* r) {
    if (s_sk.active) {
        s_sk.active = 0;
        s_ns_touched = 1;
    }
    if (r != NULL) {
        r->kick_final = 1;
    }
}

/* Render thread, render_record: the streamed record turned out not to be a native frame (a copy, a state, a capture...). The
 * GPU finishes what it has; the record is drawn again from its start by the normal path (it holds a clear of the whole EFB
 * before its first piece: the picture is the same, the GPU did the early draws twice). */
static void ns_stream_replay(Record* r) {
    s_kst.replays++;
    (void)ns_wait_gpu(); /* citro3d's queue and ours are not run together */
    gxCmdQueueStop(&s_nq);
    gxCmdQueueClear(&s_nq);
    s_ns_swap = 0;
    s_sk.active = 0;
    s_ns_touched = 1; /* the old path marks citro3d's state dirty first */
    r->kick_final = 1;
}

/* Render thread, render_record: the record's end is the last piece. 1: done (as ns_frame). */
static int ns_stream_finish(Record* r) {
    SkState* k = &s_sk;
    if (s_reset_seen != k->reset || !s_ns_synced) {
        ns_stream_abort(r); /* the GPU was reset while the frame was streamed: the state it had is gone */
        s_nss.old[NSR_SYNC]++;
        return 0;
    }
    ns_stream_run(r, r->data + r->used, r->nverts, r->nidx, r->ndirty, r->now, 1);
    r->ndirty = 0;
    s_ns_touched = 1;
    s_ns_prev_old = 0;
    s_ns_lists += s_nq.numEntries;
    if (r->present) {
        s_nss.native++;
    } else {
        s_nss.segs++;
    }
    plat_vt_frame_native(); /* no C3D_FrameEnd follows a native record: the texture tier's frame step runs here */
    k->active = 0;
    r->kick_final = 1;
    return 1;
}

/* gxsubmit=2 (plat_gpudump_list_hook): the old path's lists as they are queued */
static void ns_list_hook(const u32* w, u32 bytes) {
    if (!s_nsv_on) {
        return;
    }
    if (s_nsv_na >= NS_QMAX * 2u) {
        s_nsv_over = 1;
        return;
    }
    s_nsv_a[s_nsv_na++] = (NsEnt){w, bytes / 4u};
}

typedef struct {
    const NsEnt* e;
    u32 ne, ei, wi;
} NsCur;
/* Feeds commands until an event was fed (a draw trigger, or GPUREG_RESTART_PRIMITIVE: an immediate-mode primitive's
 * start and end); 0 at the end of the lists. */
static int nsv_step(PicaModel* m, NsCur* c) {
    while (c->ei < c->ne) {
        const NsEnt* e = &c->e[c->ei];
        if (c->wi + 1 >= e->n) {
            c->ei++;
            c->wi = 0;
            continue;
        }
        u32 hdr = e->w[c->wi + 1], extra = hdr >> 20 & 0xFFu, reg = hdr & 0xFFFFu;
        u32 len = 2u + extra;
        len += len & 1u;
        if (c->wi + len > e->n) {
            len = e->n - c->wi;
        }
        u32 d0 = m->draws;
        pica_model_feed(m, e->w + c->wi, len);
        c->wi += len;
        u32 last = (hdr >> 31) ? reg + extra : reg;
        if (m->draws != d0 || (reg <= 0x25Fu && 0x25Fu <= last)) {
            return 1;
        }
    }
    return 0;
}

/* The models are kept across records, so state one frame leaves for the next is compared too: a verified record feeds
 * the old path's lists to one model and the native lists to the other, any other record its lists to both. */
static void ns_verify(const Record* r, int vfy) {
    s_nsv_on = 0;
    if (s_nsv_over) {
        s_nsv.over++;
        pica_model_reset(s_nsv_ma); /* lists not seen: both start again */
        pica_model_reset(s_nsv_mb);
        return;
    }
    if (!vfy) {
        for (u32 i = 0; i < s_nsv_na; i++) {
            pica_model_feed(s_nsv_ma, s_nsv_a[i].w, s_nsv_a[i].n);
            pica_model_feed(s_nsv_mb, s_nsv_a[i].w, s_nsv_a[i].n);
        }
        return;
    }
    s_nsv.frames++;
    NsCur a = {s_nsv_a, s_nsv_na, 0, 0}, b = {s_ns_ent, s_ns_nent, 0, 0};
    for (u32 ev = 0;; ev++) {
        int ea = nsv_step(s_nsv_ma, &a), eb = nsv_step(s_nsv_mb, &b);
        if (!ea && !eb) {
            break;
        }
        if (ea != eb) {
            s_nsv.count++;
            if (s_nsv.logged++ < 16) {
                PLOG_W("gxsubmit verify: frame %lu: the %s path has more events (%lu in common)", (unsigned long)r->frame,
                       ea ? "citro3d" : "native", (unsigned long)ev);
            }
            break;
        }
        PicaModelDiff df;
        pica_model_cmp(s_nsv_ma, s_nsv_mb, &df);
        s_nsv.checks++;
        s_nsv.one += df.one_sided;
        if (df.differ != 0) {
            s_nsv.differ++;
            if (s_nsv.logged++ < 16) {
                PLOG_W("gxsubmit verify: frame %lu event %lu: %lu differ, first %04lx: citro3d %08lx, native %08lx",
                       (unsigned long)r->frame, (unsigned long)ev, (unsigned long)df.differ, (unsigned long)df.first_reg,
                       (unsigned long)df.first_a, (unsigned long)df.first_b);
            }
        }
    }
}

/* Render thread, before citro3d's path for a record: the dirty flags block captures dropped are marked again.
 * vfy (gxsubmit=2): the native lists of this record are built (they are compared after the old path). */
static int ns_old_begin(Record* r, int shape, int why) {
    int vfy = 0;
    if (s_ns == 2 && why == NSR_OK) {
        NsUnif keep;
        ns_unif_save(&keep);
        vfy = ns_build(r, r == &s_rec[1]);
        ns_unif_load(&keep);
    } else if (why > NSR_OK && why < NSR_N) {
        s_nss.old[why]++;
    }
    (void)shape;
    if (s_ns_touched) {
        c3d_dirty_state();
        s_ns_touched = 0;
        s_c3d_unif = 1;
        s_nss.dirty_all++;
    }
    if (s_ns == 2) {
        s_nsv_na = 0;
        s_nsv_over = 0;
        s_nsv_on = 1;
    }
    return vfy;
}

/* Render thread, after citro3d's path for a record. */
static void ns_old_end(const Record* r, int shape, int vfy) {
    s_ns_prev_old = 1;
    __atomic_store_n(&s_ns_gpu_frame, 0, __ATOMIC_RELAXED);
    if (shape != NSR_OK && shape != NSR_LISTS) {
        s_ns_bok = 0; /* the record may have changed citro3d's state the blocks were captured from */
    }
    if (!gpu_reset_pending()) {
        s_ns_synced = 1;
    }
    if (s_ns == 2) {
        ns_verify(r, vfy);
    }
}

static void ns_log(void) {
    if (!s_ns || ++s_nss.n < 300) {
        return;
    }
    PLOG_I("gxsubmit=%d, 300 frames: native %lu (and %lu segments); old path: resync %lu, stereo %lu, copy %lu, cpu draw "
           "%lu, state %lu, other %lu, list without end %lu, too many lists %lu, no room %lu; block captures %lu, "
           "citro3d dirty restores %lu; GX entries per native frame %lu; last native gpu %lu us",
           s_ns, (unsigned long)s_nss.native, (unsigned long)s_nss.segs, (unsigned long)s_nss.old[NSR_SYNC],
           (unsigned long)s_nss.old[NSR_STEREO], (unsigned long)s_nss.old[NSR_COPY], (unsigned long)s_nss.old[NSR_DRAW],
           (unsigned long)s_nss.old[NSR_STATE], (unsigned long)s_nss.old[NSR_OTHER], (unsigned long)s_nss.old[NSR_NOTAIL],
           (unsigned long)s_nss.old[NSR_LISTS], (unsigned long)s_nss.old[NSR_ROOM], (unsigned long)s_nss.caps,
           (unsigned long)s_nss.dirty_all,
           (unsigned long)(s_nss.native + s_nss.segs ? s_ns_lists / (s_nss.native + s_nss.segs) : 0),
           (unsigned long)s_ns_gpu_us);
    s_ns_lists = 0;
    if (s_spgpu) {
        PLOG_I("spgpu=%d, 300 frames: EFB clears as memory fills %lu, as quads %lu; attribute layouts as one offset word %lu, as "
               "citro3d's block %lu (per frame %lu, %lu)",
               s_spgpu, (unsigned long)s_spg.fills, (unsigned long)s_spg.quads, (unsigned long)s_spg.layoff,
               (unsigned long)s_spg.layblk, (unsigned long)(s_spg.layoff / 300u), (unsigned long)(s_spg.layblk / 300u));
        memset(&s_spg, 0, sizeof(s_spg));
    }
    if (s_ns == 2) {
        PLOG_I("gxsubmit=2 verify: frames %lu, checks %lu, differ %lu, event counts differ %lu, one-sided %lu, list "
               "overflow %lu (totals)",
               (unsigned long)s_nsv.frames, (unsigned long)s_nsv.checks, (unsigned long)s_nsv.differ,
               (unsigned long)s_nsv.count, (unsigned long)s_nsv.one, (unsigned long)s_nsv.over);
    }
    memset(&s_nss, 0, sizeof(s_nss));
}

/* gpu_shutdown: gxsubmit's queue has finished and its callback made its swap (bounded: 2 s). */
static void ns_shutdown_wait(void) {
    if (!s_ns) {
        return;
    }
    u64 t0 = svcGetSystemTick();
    while (!gxCmdQueueWait(NULL, SYSCLOCK_ARM11 / 10) && svcGetSystemTick() - t0 < 2ull * SYSCLOCK_ARM11) {
    }
    while (__atomic_load_n(&s_ns_dones, __ATOMIC_ACQUIRE) != __atomic_load_n(&s_ns_runs, __ATOMIC_ACQUIRE) &&
           svcGetSystemTick() - t0 < 2ull * SYSCLOCK_ARM11) {
        svcSleepThread(1000000LL);
    }
}

/* ---- stalltest (switch stalltest=F,MS[,g|d]; Debug mode, temporary repro, docs/PORT_3DS_SWITCHES.md) ----
 * The console hangs came after long stalls (a gpudump write on the render thread, a map load). At game frame F one
 * stall of MS ms: default the render thread sleeps where gpudump writes its files (inside the present record's frame,
 * just before C3D_FrameEnd); g: the game thread sleeps at the end of frame F instead (before the hand-over); d: the
 * render thread writes a file to the card with stdio at that point for MS ms or 8 MiB, whichever comes first (the same
 * kind of write the gpudump does, without the dump; Azahar's clock runs on during card writes, hence the size cap),
 * then deletes it. Once per boot. */
static int s_st_frame = -1, s_st_ms, s_st_kind, s_st_done; /* kind: 0 render sleep, 1 game sleep, 2 render card write */

static void stall_init(void) {
    char v[32];
    if (!plat_debug() || !plat_switch_value("stalltest", v, sizeof(v))) {
        return;
    }
    char* e;
    long f = strtol(v, &e, 10);
    long ms = *e == ',' ? strtol(e + 1, &e, 10) : -1;
    if (e == v || f < 0 || ms <= 0 || ms > 60000) {
        PLOG_W("stalltest=%s: not understood (stalltest=F,MS[,g|d])", v);
        return;
    }
    s_st_kind = *e == ',' && e[1] == 'g' ? 1 : *e == ',' && e[1] == 'd' ? 2 : 0;
    s_st_frame = (int)f;
    s_st_ms = (int)ms;
    PLOG_W("stalltest: at game frame %d the %s %d ms", s_st_frame,
           s_st_kind == 1 ? "game thread sleeps" : s_st_kind == 2 ? "render thread writes the card for" : "render thread sleeps",
           s_st_ms);
}

static void stall_card_write(u32 ms) {
    static u32 s_blk[16384]; /* 64 KiB */
    u64 t0 = svcGetSystemTick(), lim = (u64)ms * (SYSCLOCK_ARM11 / 1000u);
    u32 bytes = 0;
    FILE* f = fopen("stalltest.bin", "wb");
    if (f == NULL) {
        PLOG_W("stalltest: stalltest.bin cannot be opened; sleeping instead");
        svcSleepThread((s64)ms * 1000000LL);
        return;
    }
    while (svcGetSystemTick() - t0 < lim && bytes < (8u << 20)) { /* at most 8 MiB, the size of a large gpudump */
        s_blk[0] = bytes;
        if (fwrite(s_blk, sizeof(s_blk), 1, f) != 1) {
            break;
        }
        bytes += sizeof(s_blk);
    }
    fclose(f);
    remove("stalltest.bin");
    PLOG_W("stalltest: %lu KiB written to the card", (unsigned long)(bytes >> 10));
}

/* thread 0: the render thread (record r, before C3D_FrameEnd); 1: the game thread (frame end, before submit). */
static void stall_point(int thread, u32 frame) {
    if (s_st_frame < 0 || s_st_done || (s_st_kind == 1) != (thread == 1) || (s32)(frame - (u32)s_st_frame) < 0) {
        return;
    }
    s_st_done = 1;
    PLOG_W("stalltest: stall starts (game frame %lu, %s)", (unsigned long)frame, plat_gpu_phase_line());
    u64 t0 = svcGetSystemTick();
    if (s_st_kind == 2) {
        stall_card_write((u32)s_st_ms);
    } else {
        svcSleepThread((s64)s_st_ms * 1000000LL);
    }
    PLOG_W("stalltest: stall over after %lu ms (vblank %lu, done seq %lu)",
           (unsigned long)((svcGetSystemTick() - t0) / (SYSCLOCK_ARM11 / 1000u)), (unsigned long)plat_vblank_count(),
           (unsigned long)__atomic_load_n(&s_gpu_done_seq, __ATOMIC_ACQUIRE));
}

static int s_st_res;   /* render thread: stereo resources may exist */
static u32 s_st_last;  /* the seq of the last record drawn in stereo */
static void render_record(Record* r) {
    u64 t0 = svcGetSystemTick();
    s_rseq = r->seq;
    s_render_rec = r;
    vunif_reset();
    reap_targets();
    /* master off: the last stereo frame is two records back (C3D_FrameBegin of the one between waited for it), so the
     * right eye and the rest are free to go (outside a frame, as reap_targets) */
    if (s_st_res && !r->st_on && r->seq >= s_st_last + 2) {
        s_st_res = 0;
        stereo_release();
    }
    /* stereo (stereo.h): 0 mono, else the 2D tail's start; the 3D part is replayed once */
    u32 tail_cmds = 0, tail_zwrites = 0;
    u8* split = NULL;
    if (r->present && r->st_on && stereo_wanted()) {
        if (s_onehop == 1) {
            /* the last stereo mark (gxonehop): the tail after it is self-contained */
            split = r->oh_split >= 0 ? r->data + r->oh_split : NULL;
            tail_cmds = r->oh_tail_draws;
            tail_zwrites = r->oh_tail_z;
        } else {
            split = stereo_split(r, &tail_cmds, &tail_zwrites);
        }
    }
    if (s_gxstereo && r->present && r->st_on && s_onehop == 1 && split == NULL && stereo_wanted()) {
        s_gst.mono_frames++; /* 3D on, but the record has no split (gxstereo=1/3: it started in mono, or 3: no tail start) */
    }
    int stereo = split != NULL && stereo_begin();
    if (stereo) {
        s_st_res = 1;
        s_st_last = r->seq;
    }
    s_ohv_on = s_onehop == 2 && !stereo; /* gxonehop=2: compare mono records */
    s_ohv_gn = 0;
    /* C3D_FrameBegin waits until the GPU has finished the work queued so far (the previous record): the fence
     * for the memory of that record (gpufence). Then the vblank wait C3D_FRAME_SYNCDRAW would have made first:
     * only before a frame's first record, since a segment or a mid-frame sync (plat_gpu_sync) after it would
     * wait for one more vblank each (gpusyncall=1: before every record, as before Step 1). */
    u64 tw = svcGetSystemTick();
    gpu_reset_apply(); /* a reset the game thread asked for since the last record */
    RPHASE(1);
    if (s_hang_fired < s_hang_times && plat_gpudump_test_hang_from(r->frame)) {
        s_hang_fired++;
        PLOG_W("gpuhangtest: the render thread stops before C3D_FrameBegin of record %lu (game frame %lu)%s",
               (unsigned long)r->seq, (unsigned long)r->frame, s_hang_recover ? ", until a GPU reset is requested" : "");
        u32 want = __atomic_load_n(&s_reset_seen, __ATOMIC_ACQUIRE);
        for (;;) {
            if (s_hang_recover && __atomic_load_n(&s_reset_req, __ATOMIC_ACQUIRE) != want) {
                break; /* the hang the test pretends to be is over: the real path continues here */
            }
            svcSleepThread(s_hang_recover ? 10000000LL : 1000000000LL);
        }
        gpu_reset_apply();
    }
    u32 n_draw = 0, n_clear = 0, n_copy = 0, n_skip = 0, after_last_draw = 0; /* for the screenshot log */
    int ns_sh = -1, ns_nat = 0, ns_vfy = 0; /* gxsubmit: the record's shape (NSR_*), native, verify */
    if (s_sk.active) {
        if (s_sk.r == r && ns_shape(r) == NSR_OK) {
            ns_stream_finish(r); /* gpukick: the record's pieces went to the GPU as it was written; this is the last */
            ns_nat = 1;
            n_draw = s_ns_ndraw;
            n_clear = s_ns_nclear;
            goto ns_done;
        }
        if (s_sk.r == r) {
            ns_stream_replay(r); /* it holds a command a native frame lacks: it is drawn again whole, the way it needs */
        } else {
            ns_stream_abort(NULL);
        }
    }
    if (s_ns) {
        ns_sh = ns_shape(r);
        int why = ns_sh != NSR_OK ? ns_sh : !s_ns_synced ? NSR_SYNC : NSR_OK;
        if (why == NSR_OK && s_ns == 1) {
            if (ns_frame(r, tw)) {
                ns_nat = 1;
                n_draw = s_ns_ndraw;
                n_clear = s_ns_nclear;
                goto ns_done;
            }
            why = -1; /* counted by ns_frame */
        }
        ns_vfy = ns_old_begin(r, ns_sh, why);
    }
    if (s_gpu_fence) {
        C3D_FrameBegin(0);
        dead_park(); /* a crash or exit reset the GPU while this thread waited: nothing more is sent */
        if (gpu_reset_pending()) {
            /* The GPU was reset while this thread waited in C3D_FrameBegin for the queue: the frame is open,
             * and marking the context dirty is all it needs. */
            gpu_reset_apply();
        }
        gpu_done_publish(r->seq - 1);
        dt_reap();
        u64 tg = svcGetSystemTick();
        s_pace.gpu_wait += tg - tw;
        /* No vblank wait here; the present waits before its C3D_FrameEnd, only while the last swap
         * is not on the screen yet (pace_before_present) */
        if (s_sync_all) {
            C3D_FrameSync();
            s_pace.vb_wait += svcGetSystemTick() - tg;
        }
    } else {
        C3D_FrameBegin(s_begin_records == 0 || s_sync_all ? C3D_FRAME_SYNCDRAW : 0);
        dead_park();
    }
    RPHASE(2);
    s_begin_wait_acc += svcGetSystemTick() - tw;
    if (svcGetSystemTick() - tw > SYSCLOCK_ARM11) {
        PLOG_W("gpu: C3D_FrameBegin took %lu ms (a vblank or GX interrupt was missed, or the process was suspended)",
               (unsigned long)((svcGetSystemTick() - tw) / (SYSCLOCK_ARM11 / 1000u)));
    }
    s_begin_records++;
    s_cen.begins++;
    s_cen.records++;
    hangloc_begin(1);
    if (stereo) {
        stereo_prepare();
        s_gx_entries += STEREO_GX_ENTRIES;
    } else {
        split = NULL;
    }
    dt_issue(r->seq); /* texdt: the transfers that tile the textures made since the last record, before this record's lists */
    C3D_FrameDrawOn(s_efb);
    C3D_BindProgram(&s_prog);
    C3D_SetAttrInfo(&s_attr);
    rot_uniforms();
    static C3D_BufInfo bi;
    BufInfo_Init(&bi);
    BufInfo_Add(&bi, r->verts, sizeof(PlatGpuVertex), 5, 0x43210);
    C3D_SetBufInfo(&bi);
    rec_clean(r);
    /* shader path: vsh is on from a CMD_VSH_DRAW until the next other draw */
    static C3D_AttrInfo vai;
    static C3D_BufInfo vbi;
    int vsh_mode = 0;
    const void* v_stream = NULL;
    u32 v_layout = 0, v_scales = 0xFFFFFFFFu, v_cull = 0;
    C3D_BoolUnifSet(GPU_VERTEX_SHADER, s_uloc_vsh, false);
    if (s_direct) {
        s_gpu_valid = 0;
        s_lay_valid = 0;
        s_c3d_unif = 1;
        s_state_pending = 0;
        s_shadow_stale = 0;
        s_vpend[0] = s_vpend[1] = s_vpend[2] = 0; /* vunif_reset above: the record sets its rows again */
    }
    /* gxdirect: back to citro3d's setters (a CPU-path draw, a clear, a copy, the stereo warp, the present). The state
     * in force goes through them again when kept words or a pending state went past them. */
#define C3D_PATH()                                                          \
    do {                                                                    \
        if (s_direct) {                                                     \
            if (cur_state != NULL && (s_shadow_stale || s_state_pending)) { \
                apply_state(cur_state);                                     \
                s_cen.repath++;                                             \
                s_state_pending = 0;                                        \
                restore = 0;                                                \
                v_cull = 0;                                                 \
            }                                                               \
            s_shadow_stale = 0;                                             \
            s_gpu_valid = 0;                                                \
            s_lay_valid = 0;                                                \
            s_c3d_unif = 1;                                                 \
        }                                                                   \
    } while (0)
#define LEAVE_VSH()                                                \
    do {                                                           \
        C3D_PATH();                                                \
        if (vsh_mode) {                                            \
            vsh_mode = 0;                                          \
            s_cen.leaves++;                                        \
            C3D_BoolUnifSet(GPU_VERTEX_SHADER, s_uloc_vsh, false); \
            C3D_SetAttrInfo(&s_attr);                              \
            C3D_SetBufInfo(&bi);                                   \
            C3D_CullFace(GPU_CULL_NONE);                           \
            v_stream = NULL;                                       \
            v_cull = 0;                                            \
        }                                                          \
    } while (0)
    u8* p = r->data;
    u8* end = r->data + r->used;
    /* A clear or a copy draws with its own state (immediate mode, which
     * also replaces the vertex buffer setup): the next draw puts the last
     * GX state and the frame's vertex buffer back. */
    const PlatGpuState* cur_state = NULL;
    int restore = 0;
    u32 gdraw = 0; /* draw calls made or dropped by the gpudrawcut/gpudrawskip filter, in list order */
    /* stereo: the state in force at the 2D tail's start, for the second eye's replay */
    const void *fog_now = NULL, *split_fog = NULL;
    const PlatGpuVshConst *vc_now = NULL, *split_vc = NULL;
    const PlatGpuState* split_state = NULL;
    static PlatGpuState split_rstate; /* s_rstate at the split (deltas change s_rstate after it) */
    const PlatGpuVshLight *vl_now = NULL, *split_vl = NULL;
    u8* tail = NULL;
    int eye = 0;
    StereoTailCost stc = {0}; /* stereostats: the tail's cost per eye */
    u64 st_t = 0;
#define STEREO_SPLIT()                       \
    do {                                     \
        LEAVE_VSH();                         \
        st_t = svcGetSystemTick();           \
        stereo_snapshot();                   \
        stereo_warp(0);                      \
        s_cen.warps++;                       \
        C3D_SetAttrInfo(&s_attr);            \
        C3D_SetBufInfo(&bi);                 \
        rot_uniforms();                      \
        restore = 1;                         \
        tail = split;                        \
        stc.split_ticks = (u32)(svcGetSystemTick() - st_t); \
        st_t = svcGetSystemTick();           \
        split_state = cur_state;             \
        if (cur_state != NULL) {             \
            split_rstate = s_rstate;         \
        }                                    \
        split_fog = fog_now;                 \
        split_vc = vc_now;                   \
        split_vl = vl_now;                   \
        split = NULL;                        \
    } while (0)
eye_again:
    while (p < end) {
        if (p == split) {
            STEREO_SPLIT();
        }
        hangloc_tick();
        CmdHead* h = (CmdHead*)p;
        u8* body = p + sizeof(CmdHead);
        p = body + h->size;
        if (eye == 1) {
            stereo_tail_count(&stc, h->type == CMD_OH_WORDS   ? STC_WORDS
                                    : h->type == CMD_OH_FLUSH ? STC_FLUSH
                                    : h->type == CMD_OH_UNIF  ? STC_UNIF
                                    : h->type == CMD_OH_MARK  ? STC_MARK
                                                              : STC_OTHER);
        }
        switch (h->type) {
        case CMD_STATE_DELTA: {
            if (cur_state == NULL) {
                break; /* never: a delta follows a full state in its record */
            }
            const u32* d = (const u32*)body;
            u32* w = (u32*)&s_rstate;
            for (u32 i = 0; i < d[0]; i++) {
                w[d[1 + 2 * i]] = d[2 + 2 * i];
            }
            if (s_direct) {
                s_state_pending = 1; /* sent at the next draw */
                break;
            }
            apply_state(cur_state); /* cull none */
            restore = 0;
            v_cull = 0;
            break;
        }
        case CMD_STATE:
            s_rstate = *(const PlatGpuState*)body;
            cur_state = &s_rstate;
            if (s_direct) {
                s_state_pending = 1;
                break;
            }
            apply_state(cur_state); /* cull none */
            restore = 0;
            v_cull = 0;
            break;
        case CMD_FOG:
            fog_bind(body);
            fog_now = body;
            break;
        case CMD_DRAW: {
            const u32* d = (const u32*)body;
            u32 dn = d[1] & ~CMD_DRAW_DROP;
            if (cur_state == NULL) {
                n_skip++;
            }
            if (cur_state != NULL && dn >= 3) {
                LEAVE_VSH();
                if (restore || s_state_pending) {
                    apply_state(cur_state);
                    restore = 0;
                    s_state_pending = 0;
                }
                if (s_scissor_empty) {
                    scissor_skip_log();
                    break;
                }
                /* gxonehop=1: the recording thread asked the filter (one count with the shader draws) */
                if (s_onehop == 1 ? !(d[1] & CMD_DRAW_DROP) : plat_gpudump_draw_filter(r->frame, r->seq, gdraw++)) {
                    C3D_DrawArrays(GPU_TRIANGLES, (int)d[0], (int)(dn - dn % 3));
                    s_cen.cpu_draws++;
                }
                n_draw++;
                after_last_draw = 0;
            }
            break;
        }
        case CMD_VSH_LIGHT:
            vsh_apply_light((const PlatGpuVshLight*)body);
            vl_now = (const PlatGpuVshLight*)body;
            break;
        case CMD_VSH_CONST:
            vsh_apply_const((const PlatGpuVshConst*)body);
            vc_now = (const PlatGpuVshConst*)body;
            break;
        case CMD_VSH_DRAW:
        case CMD_VSH_DRAWP: {
            /* the two bodies share their first four fields; DRAWP's indices are its own (linear memory) */
            const VshDraw* d = (const VshDraw*)body;
            const u16* d_idx;
            u32 d_count;
            if (cur_state == NULL) {
                n_skip++;
                break;
            }
            if (h->type == CMD_VSH_DRAWP) {
                d_idx = ((const VshDrawP*)body)->idx;
                d_count = ((const VshDrawP*)body)->count;
                if (d_count < 3) {
                    break;
                }
                if (!ixpool_ok(d_idx, d_count)) {
                    static u32 s_logged;
                    if (s_logged++ == 0) {
                        PLOG_E("gpu: drawp indices %p +%lu outside the index ranges: draw skipped", (const void*)d_idx,
                               (unsigned long)d_count);
                    }
                    break;
                }
            } else {
                if (d->count < 3 || d->first + d->count > r->nidx) {
                    break; /* bounds: never draw past the index arena */
                }
                d_idx = r->idx + d->first;
                d_count = d->count;
            }
            if (s_direct) {
                RPHASE(9);
                if (!vsh_mode) {
                    vsh_mode = 1;
                    C3D_BoolUnifSet(GPU_VERTEX_SHADER, s_uloc_vsh, true);
                    s_c3d_unif = 1;
                    v_stream = NULL;
                }
                s_cen_site = 2;
                c3d_flush(); /* citro3d's pending words first: the words below must not be overwritten by them */
                if (restore || s_state_pending || s_gpu_valid != 7) {
                    if (direct_state(cur_state)) {
                        v_cull = 0;
                    }
                    restore = 0;
                    s_state_pending = 0;
                }
                if (s_scissor_empty) {
                    scissor_skip_log();
                    RPHASE(3);
                    break;
                }
                if (!s_lay_valid || d->stream != v_stream || d->layout != v_layout) {
                    direct_layout(d->stream, d->layout, &vai, &vbi);
                    v_stream = d->stream;
                    v_layout = d->layout;
                }
                if (d->scales != v_scales) {
                    vsh_apply_scales(d->scales);
                    v_scales = d->scales;
                }
                if (d->cull != v_cull) {
                    direct_cull(vsh_cull(d->cull));
                    v_cull = d->cull;
                }
                direct_unif_flush();
                direct_draw(d_idx, d_count);
                n_draw++;
                after_last_draw = 0;
                RPHASE(3);
                break;
            }
            if (restore) {
                apply_state(cur_state); /* also sets cull none */
                restore = 0;
                v_cull = 0;
            }
            if (s_scissor_empty) {
                scissor_skip_log();
                break;
            }
            if (!vsh_mode) {
                vsh_mode = 1;
                C3D_BoolUnifSet(GPU_VERTEX_SHADER, s_uloc_vsh, true);
                v_stream = NULL;
            }
            if (d->stream != v_stream || d->layout != v_layout) {
                vsh_apply_layout(d->stream, d->layout, &vai, &vbi);
                v_stream = d->stream;
                v_layout = d->layout;
            }
            if (d->scales != v_scales) {
                vsh_apply_scales(d->scales);
                v_scales = d->scales;
            }
            if (d->cull != v_cull) {
                C3D_CullFace(vsh_cull(d->cull));
                v_cull = d->cull;
            }
            if (plat_gpudump_draw_filter(r->frame, r->seq, gdraw++)) {
                C3D_DrawElements(GPU_TRIANGLES, (int)d_count, C3D_UNSIGNED_SHORT, d_idx);
            }
            n_draw++;
            after_last_draw = 0;
            break;
        }
        case CMD_OH_WORDS: {
            const OhWords* c = (const OhWords*)body;
            RPHASE(9);
            if (c->tail != 0 && ck_submit(c)) {
                /* gxchunk: submitted as a command list of its own (its end flushes the framebuffer after draws) */
                n_draw += c->draws;
                after_last_draw = c->draws ? 0 : after_last_draw;
            } else {
                if (c->nc != 0) {
                    ck_put_calls(r, c); /* gxcall: the calls become the chunks' words (a copy of the run) */
                } else {
                    cmd_put(c->w, c->n);
                }
                if (c->draws) {
                    C3DX_FLAGS |= C3DXF_DRAWUSED;
                    n_draw += c->draws;
                    after_last_draw = 0;
                }
            }
            s_shadow_stale = 1;
            s_orst.chunks++;
            s_orst.words += c->n;
            RPHASE(3);
            break;
        }
        case CMD_OH_FLUSH:
            if (!vsh_mode) {
                vsh_mode = 1;
                C3D_BoolUnifSet(GPU_VERTEX_SHADER, s_uloc_vsh, true);
                s_c3d_unif = 1;
            }
            s_cen_site = 3;
            c3d_flush();
            break;
        case CMD_OH_UNIF:
            oh_apply_unif(((const OhUnif*)body)->lit, ((const OhUnif*)body)->lcount);
            break;
        case CMD_OH_CAPTURE:
            oh_capture((OhCap*)body);
            s_shadow_stale = 1;
            break;
        case CMD_OH_MARK:
            if (s_onehop == 2) {
                s_gpu_valid = 0; /* as the one-hop words drop what they hold here */
                s_lay_valid = 0;
            } else if (stereo && (u8*)h == tail) {
                /* the split: what the tail needs that its own words do not send */
                const OhMark* m = (const OhMark*)body;
                oh_apply_unif(m->lit, m->lcount);
                if (m->n1 > 0) {
                    cmd_put(m->w, m->n1);
                }
                if (m->flush) {
                    /* gxstereo=3: what CMD_OH_FLUSH does before the first draw of the old tail */
                    if (!vsh_mode) {
                        vsh_mode = 1;
                        C3D_BoolUnifSet(GPU_VERTEX_SHADER, s_uloc_vsh, true);
                        s_c3d_unif = 1;
                    }
                    s_cen_site = 4;
                    c3d_flush();
                }
                if (m->n > m->n1) {
                    cmd_put(m->w + m->n1, m->n - m->n1);
                }
                if (m->lay != NULL) {
                    const OhCap* c = m->lay;
                    const OhCap* src = c->ref != NULL && c->ref->n > 0 ? c->ref : c;
                    if (src->n > 0) {
                        cmd_put(src->res, src->n);
                    } else {
                        OhCap t; /* not kept: the setters run again, as at its first capture */
                        memset(&t, 0, sizeof(t));
                        t.cls = c->cls;
                        t.key[0] = c->key[0];
                        t.key[1] = c->key[1];
                        oh_capture(&t);
                    }
                }
                s_shadow_stale = 1;
                s_orst.marks++;
            }
            break;
        case CMD_CLEAR: {
            const u32* d = (const u32*)body;
            LEAVE_VSH();
            s_cen.clears++;
            draw_rect_quad(r, (u16)d[0], (u16)(d[0] >> 16), (u16)d[1], (u16)(d[1] >> 16), d[2], d[3] & 0xFFFFFF,
                           (d[3] >> 24) & 1, (d[3] >> 25) & 1);
            n_clear++;
            after_last_draw |= 1;
            C3D_SetAttrInfo(&s_attr);
            C3D_SetBufInfo(&bi);
            restore = 1;
            break;
        }
        case CMD_COPY: {
            const u32* d = (const u32*)body;
            LEAVE_VSH();
            RPHASE(6);
            s_cen.copies++;
            copy_to_texture((u16)d[0], (u16)(d[0] >> 16), (u16)d[1], (u16)(d[1] >> 16), d[3], d[4] & 0xFFFF,
                            d[4] >> 16);
            RPHASE(3);
            n_copy++;
            after_last_draw |= 2;
            C3D_SetAttrInfo(&s_attr);
            C3D_SetBufInfo(&bi);
            restore = 1;
            break;
        }
        default: break;
        }
    }
    LEAVE_VSH();
    if (stereo) {
        if (split != NULL) {
            STEREO_SPLIT(); /* the record ends with its 3D part */
        }
        stc.tail_ticks[eye] = (u32)(svcGetSystemTick() - st_t);
        present(stereo_eye_target(eye));
        if (eye == 0) {
            /* the right eye: its warp, then the same 2D tail from the same state */
            eye = 1;
            st_t = svcGetSystemTick();
            stereo_warp(1);
            s_cen.warps++;
            C3D_SetAttrInfo(&s_attr);
            C3D_SetBufInfo(&bi);
            rot_uniforms();
            vunif_reset(); /* the warp set uniforms of its own */
            if (split_state != NULL) {
                s_rstate = split_rstate;
            }
            cur_state = split_state;
            restore = 1;
            if (s_direct) {
                s_state_pending = cur_state != NULL; /* citro3d's setters saw the record's last state, not this one */
                s_gpu_valid = 0;
                s_lay_valid = 0;
                s_c3d_unif = 1;
            }
            v_stream = NULL;
            v_scales = 0xFFFFFFFFu;
            v_cull = 0;
            if (split_fog != NULL) {
                fog_bind(split_fog);
            }
            if (split_vl != NULL) {
                vsh_apply_light(split_vl);
            }
            if (split_vc != NULL) {
                vsh_apply_const(split_vc);
            }
            p = tail;
            stc.warp1_ticks = (u32)(svcGetSystemTick() - st_t);
            st_t = svcGetSystemTick();
            goto eye_again;
        }
    } else if (r->present) {
        present(s_screen);
        if (s_flkeye) {
            fk_queue(r->seq, 1); /* flkeye: after the quad's list, before the frame's own screen transfer */
        }
    }
#undef STEREO_SPLIT
#undef LEAVE_VSH
#undef C3D_PATH
    if (s_onehop == 2) {
        if (s_ohv_on) {
            ohv_compare(r);
        }
        s_ohv_on = 0;
    }
    RPHASE(7);
    gpudump_note();
    if (r->present) {
        stall_point(0, r->frame); /* stalltest: where gpudump writes its files */
    }
    hangloc_end();
    if (r->present) {
        pace_before_present(r);
    }
    frame_end();
    if (s_ns) {
        ns_old_end(r, ns_sh, ns_vfy);
    }
ns_done:
    RPHASE(0);
    if (r->present) {
        direct_log();
    }
    s_stats.render_us = (u32)((svcGetSystemTick() - t0) / (SYSCLOCK_ARM11 / 1000000u));
    if (ns_nat) {
        /* the queues that finished since the last presented record read them: a streamed frame ran two */
        u32 g = r->present ? __atomic_exchange_n(&s_ns_gpu_frame, 0, __ATOMIC_RELAXED) : s_stats.gpu_us;
        s_stats.gpu_us = r->present && g == 0 ? s_ns_gpu_us : g;
    } else {
        s_stats.gpu_us = (u32)(C3D_GetDrawingTime() * 1000.0f);
    }
    if (r->present) {
        s_gpu_sum_t += s_stats.gpu_us;
        s_gpu_sum_n++;
        s_stats.begin_wait_us = (u32)(s_begin_wait_acc / (SYSCLOCK_ARM11 / 1000000u));
        s_stats.records = s_begin_records;
        s_begin_wait_acc = 0;
        s_begin_records = 0;
    }
    if (r->present) {
        if (stereo) {
            stereo_tail_cost(&stc);
        }
        if (s_gxstereo) {
            s_gst.st_frames += stereo;
            s_gst.late += stereo && !r->oh_st;
            static u32 s_gst_n;
            if (++s_gst_n == 600) {
                s_gst_n = 0;
                PLOG_I("gxstereo=%d, 600 frames: stereo %lu (from records started in mono %lu), 3D on but mono %lu; "
                       "records started in mono %lu; marks written %lu, left out%s %lu",
                       s_gxstereo, (unsigned long)s_gst.st_frames, (unsigned long)s_gst.late,
                       (unsigned long)s_gst.mono_frames, (unsigned long)s_gst.mono_recs, (unsigned long)s_gst.marks,
                       s_gxstereo == 2 ? " by gxstereo=1" : "", (unsigned long)s_gst.skipped);
                if (s_gxstereo >= 3) {
                    PLOG_I("gxstereo=%d tail start: marks left empty %lu, written in full (a block with no id) %lu, starts "
                           "built %lu (%lu words), not buildable %lu%s",
                           s_gxstereo, (unsigned long)s_gst.tail_marks, (unsigned long)s_gst.nodefer,
                           (unsigned long)s_gst.tail_built, (unsigned long)s_gst.tail_words, (unsigned long)s_gst.tail_bad,
                           s_gxstereo == 3 ? " (each one a mono frame)" : "");
                    if (s_gxstereo == 4) {
                        st_verify_log();
                    }
                }
                memset(&s_gst, 0, sizeof(s_gst));
            }
        }
        if (r->st_on) {
            stereo_frame_done(stereo, s_stats.render_us, s_stats.gpu_us, tail_cmds, tail_zwrites);
        }
        ns_log();
    }
    if (s_flkeye) {
        flkeye_frame(r->present, r->seq);
    }
    if (r->present && s_shots_every) {
        take_shot(r);
        if (s_shot_due) {
            char path[48];
            snprintf(path, sizeof(path), "shots/%05lu.ppm", (unsigned long)s_shot_due);
            s_shot_due = 0;
            PLOG_I("shot %s: record of %lu bytes has %lu draws (%lu without a state), %lu clears, %lu copies; after the last draw:%s%s", path,
                   (unsigned long)r->used, (unsigned long)n_draw, (unsigned long)n_skip, (unsigned long)n_clear, (unsigned long)n_copy,
                   after_last_draw & 1 ? " clear" : "", after_last_draw & 2 ? " copy" : "");
            capture_efb(r, path); /* its GPU copy waits for the frame's commands */
            stereo_shot(path, stereo);
        }
    }
    if (r->shot) {
        capture_efb(r, r->shot_path);
        stereo_shot(r->shot_path, stereo); /* the screen too: eyes in stereo, .M.ppm with switch scrshot (wide modes) */
        r->shot = 0;
    }
}

/* ---- APT suspend, sleep and exit ----
 *
 * The hook runs on the thread that calls aptMainLoop: the game thread, at a
 * frame boundary, so the game thread is never mid-record and never touches
 * citro3d. libctru calls the hooks newest first, before it releases the GPU
 * (suspend, sleep) or after the app asked to leave (exit). citro3d's own hook
 * (C3Di_AptEventHook) on suspend waits for its GX queue to drain and stops
 * the vblank callbacks; on restore it marks all of its cached state dirty and
 * restarts the vblank callbacks. It does not know about this render thread.
 *
 * What the render thread can be doing when the hook runs:
 *  1. waiting for a record (s_submit): nothing to close, nothing pending.
 *  2. a record submitted (s_busy) but not started: it must not start, or
 *     C3D_FrameBegin would queue GPU work after the right is released and the
 *     next C3D_FrameBegin would wait forever for a queue that never finishes.
 *     It parks in render_gate() with the record kept.
 *  3. in render_record before C3D_FrameBegin, or in C3D_FrameBegin's
 *     C3D_FrameSync/queue wait: the vblank callbacks still run (citro3d stops
 *     them only after this hook), so it gets through and renders the record.
 *  4. between C3D_FrameBegin and C3D_FrameEnd: a frame is open, so it must
 *     finish. A frame is never open across records: every record, a
 *     mid-frame segment included, is a whole FrameBegin..FrameEnd.
 *  5. after C3D_FrameEnd: the command list and the screen transfer are queued
 *     and run asynchronously. Waiting for the record does not wait for the
 *     GPU; citro3d's hook that runs right after ours does (gxCmdQueueWait),
 *     and the render thread can queue nothing more in between.
 * So the hook sets the hold first, waits until the render thread is idle or
 * parked (never waits for the game thread), and the render thread's gate keeps
 * it parked until the hold clears. Restore and wake are handled by a second
 * hook registered before C3D_Init, so it runs after citro3d's restore and the
 * render thread never races citro3d's dirty-flag update. */
#define APT_HOLD_SUSPEND 1u
#define APT_HOLD_SLEEP 2u
#define APT_HOLD_EXIT 4u
static aptHookCookie s_apt_first, s_apt_last;
/* Render thread, before a record: 1 = replay it, 0 = drop it (exiting). */
static int render_gate(void) {
    if (!__atomic_load_n(&s_apt_hold, __ATOMIC_ACQUIRE)) {
        return 1;
    }
    __atomic_store_n(&s_apt_parked, 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&s_apt_hold, __ATOMIC_ACQUIRE) && !__atomic_load_n(&s_apt_discard, __ATOMIC_ACQUIRE)) {
        svcSleepThread(5000000LL);
    }
    __atomic_store_n(&s_apt_parked, 0, __ATOMIC_RELEASE);
    return !__atomic_load_n(&s_apt_discard, __ATOMIC_ACQUIRE);
}

/* Runs first (registered after C3D_Init). */
static void apt_hook_first(APT_HookType type, void* param) {
    (void)param;
    u32 bit;
    const char* what;
    switch (type) {
    case APTHOOK_ONSUSPEND: bit = APT_HOLD_SUSPEND; what = "suspend"; break;
    case APTHOOK_ONSLEEP: bit = APT_HOLD_SLEEP; what = "sleep"; break;
    case APTHOOK_ONEXIT: bit = APT_HOLD_EXIT; what = "exit"; break;
    default: return;
    }
    if (__atomic_load_n(&s_apt_off, __ATOMIC_ACQUIRE)) {
        return;
    }
    if (type == APTHOOK_ONEXIT) {
        __atomic_store_n(&s_apt_discard, 1, __ATOMIC_RELEASE); /* a parked record is dropped */
    }
    __atomic_fetch_or(&s_apt_hold, bit, __ATOMIC_ACQ_REL);
    int ok = 1;
    if (s_threaded) {
        /* Idle (not busy) or parked with its record unstarted. Bounded: a wedged render
         * thread must not turn into a hang of the whole console. */
        u64 t0 = svcGetSystemTick();
        while (__atomic_load_n(&s_busy, __ATOMIC_ACQUIRE) && !__atomic_load_n(&s_apt_parked, __ATOMIC_ACQUIRE)) {
            if (svcGetSystemTick() - t0 > 4ull * SYSCLOCK_ARM11) {
                ok = 0;
                break;
            }
            svcSleepThread(200000LL);
        }
    }
    /* gxsubmit: a native frame runs on the port's own GX queue. citro3d's hook (next) waits only for citro3d's
     * queue, so without this wait APT took the GPU away with that frame in flight (3dbrew GPU/Pitfalls). Bounded
     * (2 s); nothing to wait for with gxsubmit=0. */
    ns_shutdown_wait();
    if (ok) {
        PLOG_I("gpu: %s: render idle, frame closed", what);
    } else {
        PLOG_W("gpu: %s: the render thread did not go idle in 4 s, going on", what);
    }
}

/* Runs last (registered before C3D_Init), after citro3d's restore. */
static void apt_hook_last(APT_HookType type, void* param) {
    (void)param;
    u32 bit;
    switch (type) {
    case APTHOOK_ONRESTORE: bit = APT_HOLD_SUSPEND; break;
    case APTHOOK_ONWAKEUP: bit = APT_HOLD_SLEEP; break;
    default: return;
    }
    if (__atomic_load_n(&s_apt_off, __ATOMIC_ACQUIRE)) {
        return;
    }
    s_ns_synced = 0; /* gxsubmit: citro3d marked its state dirty; it is sent by the next record on its path */
    u32 left = __atomic_and_fetch(&s_apt_hold, ~bit, __ATOMIC_ACQ_REL);
    if (left == 0) {
        PLOG_I("gpu: resume");
    }
}

/* ---- GPU hang reset ----
 * Game thread: a fence wait or a wait for the render thread timed out, so the GPU is hung (a PICA hang does not
 * end by itself). gpu_reset_try resets the GPU core and unsticks libctru's GX queue (ctrdk gpureset), which
 * lets the render thread's C3D_FrameBegin return, then asks the render thread to rebuild citro3d. At most 3
 * resets within 10 s: after that the waits go on and the watchdog's crash path takes over.
 * Render thread: gpu_reset_apply runs at the start of the next record or right after C3D_FrameBegin
 * returns. It calls citro3d's own APT hook with APTHOOK_ONRESTORE, which marks the whole context dirty so the
 * next frame sends program, shader, buffers, targets, textures and state again (what citro3d does after a
 * suspend, when the GPU lost its state). Not C3D_Fini and C3D_Init: Fini destroys all render targets and Init
 * keeps stale pointers undirtied. The record in hand is replayed whole, so nothing but the frame the GPU hung
 * on is lost. Per-record caches need nothing: the game thread starts every
 * record with a full state and the render thread applies a full state at its first command. */
static int gpu_reset_pending(void) { return __atomic_load_n(&s_reset_req, __ATOMIC_ACQUIRE) != s_reset_seen; }

static int gpu_reset_try(const char* why) {
    if (!s_threaded || __atomic_load_n(&s_apt_hold, __ATOMIC_ACQUIRE) || s_dead) {
        return 0;
    }
    /* Only a render thread that waits for the GPU (phase 1: C3D_FrameBegin's queue wait, gxsubmit's queue wait, the
     * gpuhangtest stop) can be waiting for a hung GPU. In any other phase it is doing CPU or card work (a gpudump
     * write, a long replay, a map-load copy): the GPU is idle and a reset would throw away the GPU state citro3d sent
     * in earlier frames while a frame is open, so the frame's list would run on a reset GPU. */
    if (s_rphase != 1) {
        static u32 s_not_gpu;
        if (s_not_gpu++ % 8 == 0) {
            PLOG_W("gpu: %s: no GPU reset, the render thread is not waiting for the GPU (%s)", why, plat_gpu_phase_line());
        }
        return 0;
    }
    /* A process that was suspended (Rosalina menu) wakes with its timeouts expired: wait a little and see
     * whether anything moves before touching the GPU. */
    u32 done0 = __atomic_load_n(&s_gpu_done_seq, __ATOMIC_ACQUIRE), rseq0 = s_rseq, ph0 = s_rphase;
    svcSleepThread(100000000LL);
    if (__atomic_load_n(&s_gpu_done_seq, __ATOMIC_ACQUIRE) != done0 || s_rseq != rseq0 || s_rphase != ph0) {
        return 0;
    }
    static int given_up; /* once given up, for good: the watchdog's crash path is the way out */
    if (given_up || !gpureset_allow(&s_reset_lim, 3, 10000)) {
        if (!given_up) {
            given_up = 1;
            PLOG_E("gpu: the GPU hung again after %lu resets within 10 s (%s): no more resets, the watchdog takes over",
                   (unsigned long)s_reset_count, why);
        }
        return 0;
    }
    u32 n = ++s_reset_count;
    Result rc = exitgpu_hang_reset();
    PLOG_W("gpu: GPU hang (%s): reset #%lu done, GSPGPU_ResetGpuCore %08lX; %s", why, (unsigned long)n,
           (unsigned long)rc, plat_gpu_phase_line());
    __atomic_fetch_add(&s_reset_req, 1, __ATOMIC_ACQ_REL);
    return 1;
}

/* Render thread. */
static void gpu_reset_apply(void) {
    u32 req = __atomic_load_n(&s_reset_req, __ATOMIC_ACQUIRE);
    if (req == s_reset_seen) {
        return;
    }
    u32 old = s_rphase;
    RPHASE(8);
    c3d_dirty_all();
    s_ns_synced = 0; /* gxsubmit: the GPU lost the shader and every register: the next record takes citro3d's path */
    s_begin_records = 0; /* the next record's C3D_FrameBegin takes the vblank wait again */
    s_begin_wait_acc = 0;
    s_reset_seen = req;
    RPHASE(old);
    PLOG_I("gpu: citro3d state marked dirty after GPU reset #%lu", (unsigned long)req);
}

/* No C3D_Fini and C3D_Init: Fini destroys every render target (and frees their VRAM), and Init keeps the
 * old bound program and buffers without marking them dirty. citro3d has its own recovery for a GPU that
 * lost its state, the APT hook's APTHOOK_ONRESTORE branch: it marks the whole context dirty (program,
 * shader code, buffers, targets, textures, texenv, effects, uniforms) so that the next frame sends
 * everything again, and starts the vblank callbacks. It is called here with the same argument. The hook is
 * found in libctru's list (the cookie that is neither of ours). The GX queue is left alone: the next
 * C3D_FrameBegin waits for it and clears it (gpureset_core already ended it if the GPU was hung).
 * Also gxsubmit's return to citro3d's path after native frames (render thread). */
static void c3d_dirty_all(void) {
    aptHookCookie* c3d_hook = NULL;
    for (aptHookCookie* h = s_apt_first.next; h != NULL && c3d_hook == NULL; h = h->next) {
        if (h->callback != apt_hook_first && h->callback != apt_hook_last) {
            c3d_hook = h;
        }
    }
    for (aptHookCookie* h = s_apt_last.next; h != NULL && c3d_hook == NULL; h = h->next) {
        if (h->callback != apt_hook_first && h->callback != apt_hook_last) {
            c3d_hook = h;
        }
    }
    if (c3d_hook == NULL) {
        plat_fatal("gpu: citro3d's APT hook not found after a GPU reset");
    }
    c3d_hook->callback(APTHOOK_ONRESTORE, c3d_hook->param);
}

static void render_thread(void* arg) {
    (void)arg;
    plat_crash_install_thread();
    plat_thread_register("render", 64 * 1024);
    for (;;) {
        LightEvent_Wait(&s_submit);
        if (__atomic_load_n(&s_render_quit, __ATOMIC_ACQUIRE)) {
            return;
        }
        plat_a9l_beat(1, 0); /* ARM9 channel heartbeat (switch arm9link) */
        while (s_dead) {
            if (__atomic_load_n(&s_render_quit, __ATOMIC_ACQUIRE)) {
                return;
            }
            svcSleepThread(50000000LL);
        }
        if (!__atomic_load_n(&s_busy, __ATOMIC_ACQUIRE)) {
            kick_handle(); /* gpukick: a piece of the record the writer still writes (or a wake with no record) */
            continue;
        }
        Record* rr = &s_rec[__atomic_load_n(&s_render_idx, __ATOMIC_ACQUIRE)];
        if (render_gate()) {
            plat_pmu_begin(PLAT_PMU_RENDER);
            render_record(rr);
            plat_pmu_end(PLAT_PMU_RENDER);
        } else {
            ns_stream_abort(rr);
            gpu_done_publish(rr->seq); /* not replayed (no GPU access now): nothing of it is in flight */
        }
        __atomic_store_n(&s_busy, 0, __ATOMIC_RELEASE);
        LightEvent_Signal(&s_done);
    }
}

/* ---- Pixel peek ---- */

uint32_t plat_gpu_peek_argb(uint16_t x, uint16_t y) {
    plat_gpu_sync();
    float tx, ty, tw, th;
    efb_to_target_rect(x, y, 1, 1, &tx, &ty, &tw, &th);
    u32 px = (u32)tx, py = (u32)TARGET_H - 1 - (u32)ty; /* viewport y counts up from the last memory row */
    const u32* buf = (const u32*)s_efb->frameBuf.colorBuf;
    u32 idx = ((py >> 3) * (TARGET_W >> 3) + (px >> 3)) * 64 + ((px & 1) | ((py & 1) << 1) | ((px & 2) << 1) |
                                                                  ((py & 2) << 2) | ((px & 4) << 2) | ((py & 4) << 3));
    if (s_peekinval) {
        /* VRAM is mapped cacheable (qtmbench pte: inner WB-WA, outer WT): a line read by an earlier peek can still
         * hold what was there before the GPU drew. The CPU never writes the EFB, so the invalidate drops nothing. */
        GSPGPU_InvalidateDataCache((const void*)((uintptr_t)&buf[idx] & ~31u), 32);
    }
    u32 v = buf[idx]; /* RGBA8: R in the top byte */
    return (v & 0xFF) << 24 | v >> 8;
}

/* ---- Switch flkeye=N (Debug only): finds one-frame picture spikes on the console ----
 *
 * Owner report: stray triangles for single frames, none of the code-level detectors fire. This looks at the symptom.
 * After each presented record the GPU copies the top screen target (240x400 RGB8, the picture as sent to the LCD) to a
 * small linear buffer (RGB565) with the transfer engine's 2x2 downscale (120x200, 48000 bytes); the CPU never writes VRAM.
 * A ring of 4 keeps the last tested pictures and the ones in flight. When picture k+1 arrives, pixel p of picture k is a spike pixel when
 *   d(k,k-1) > FK_T and d(k,k+1) > FK_T and d(k+1,k-1) <= FK_T2   (d = largest channel difference)
 * i.e. k differs from both neighbours and the neighbours agree. More than FK_M spike pixels make a spike frame:
 * one log line and the three pictures as PPM (upright, 200x120) in flkeye/, at most FK_SETS sets.
 * The copy is an entry of the record's own GX queue and nothing waits for it; a picture is tested after the next record
 * has waited for the GPU. The status line tells the cost. Nothing runs when the switch is absent. */
#define FK_W 120
#define FK_H 200
#define FK_BYTES (FK_W * FK_H * 2) /* RGB565: the linear heap has room for four of them, not four of RGB8 */
#define FK_T 40  /* a pixel differs from a picture when a channel differs by more than this (of 255) */
#define FK_T2 24 /* the two neighbours agree when no channel differs by more than this */
#define FK_M 10  /* spike pixels (of 24000) that make a spike frame */
#define FK_WARM 360 /* the first presented frames are warm-up: spikes in them are counted apart, not saved */
#define FK_SETS 20
static u8 s_fk_mask[FK_W * FK_H]; /* the spike pixels of the frame under test */
static u32 s_fk_solid = 11;       /* switch flkeyem: a spike frame has more solid spike pixels than this */
static u8* s_fk[4]; /* the ring of small pictures (linear memory) */
static u32 s_fk_warm, s_fk_n, s_fk_spikes, s_fk_sets, s_fk_xfer_us, s_fk_test_us, s_fk_log_n, s_fk_last_log;

static inline void fk_rgb(u32 p, int* r, int* g, int* b) { /* RGB565 to 8 bits a channel */
    u32 r5 = p >> 11, g6 = (p >> 5) & 63, b5 = p & 31;
    *r = (int)(r5 << 3 | r5 >> 2);
    *g = (int)(g6 << 2 | g6 >> 4);
    *b = (int)(b5 << 3 | b5 >> 2);
}

static inline u32 fk_d(const u8* pa, const u8* pb) {
    int a[3], b[3];
    fk_rgb(*(const u16*)pa, &a[0], &a[1], &a[2]);
    fk_rgb(*(const u16*)pb, &b[0], &b[1], &b[2]);
    int d0 = a[0] - b[0], d1 = a[1] - b[1], d2 = a[2] - b[2];
    d0 = d0 < 0 ? -d0 : d0;
    d1 = d1 < 0 ? -d1 : d1;
    d2 = d2 < 0 ? -d2 : d2;
    return (u32)(d0 > d1 ? (d0 > d2 ? d0 : d2) : (d1 > d2 ? d1 : d2));
}

static void fk_save(const u8* img, const char* path) {
    u8* out = malloc(24 + FK_W * FK_H * 3);
    if (out == NULL) {
        return;
    }
    size_t n = (size_t)sprintf((char*)out, "P6\n%d %d\n255\n", FK_H, FK_W);
    for (int y = 0; y < FK_W; y++) { /* upright: x = memory row, y from the top = 119 - memory column */
        for (int x = 0; x < FK_H; x++) {
            int r, g, b;
            fk_rgb(((const u16*)img)[(u32)x * FK_W + (u32)(FK_W - 1 - y)], &r, &g, &b);
            out[n++] = (u8)r;
            out[n++] = (u8)g;
            out[n++] = (u8)b;
        }
    }
    plat_sd_write_file_own(path, out, n, 0);
}

/* flkeye never waits for the GPU and never queues on citro3d's queue. fk_queue (render thread, inside ns_frame, queue
 * s_nq bound) adds the downscale as the entry after the present's screen transfer; the queue runs it with the rest of the
 * record. flkeye_frame (render thread, the end of every record) tests a picture once s_gpu_done_seq says its record is
 * finished (the next record's wait for the GPU proved it). A present record that did not go the native way (old path,
 * stereo) queues no picture: the run of pictures restarts after it. */
#define FK_RING 4 /* up to 2 pictures in flight, 2 tested ones kept (the third of a test is the new one) */
typedef struct {
    u32 seq, gap;
} FkPend;
static FkPend s_fk_pend[FK_RING];
static u32 s_fk_np, s_fk_q, s_fk_gap, s_fk_run, s_fk_last_seq;
static u32 s_fk_hist[3]; /* the ring slots of the last three tested pictures, oldest first */

/* old: citro3d's frame is open (the old path): its list so far becomes a queue entry first (C3D_FrameSplit), the
 * transfer follows it. Else the native queue s_nq is bound. */
static void fk_queue(u32 seq, int old) {
    if (s_fk[0] == NULL) {
        for (int i = 0; i < FK_RING; i++) {
            s_fk[i] = linearAlloc(FK_BYTES);
            if (s_fk[i] == NULL) {
                static u32 s_fk_warned;
                if (s_fk_warned++ % 200 == 0) {
                    PLOG_W("flkeye: no linear memory (%lu KiB x %d, slot %d, free %lu KiB) yet, retrying", (unsigned long)(FK_BYTES >> 10), FK_RING, i, (unsigned long)(linearSpaceFree() >> 10));
                }
                while (i-- > 0) {
                    linearFree(s_fk[i]);
                    s_fk[i] = NULL;
                }
                s_fk_gap = 1;
                return;
            }
        }
        plat_sd_mkdir("flkeye");
    }
    if (s_fk_np >= 2 || (old ? s_gx_entries + 3 > 24 : s_nq.numEntries + 2u > s_nq.maxEntries)) {
        s_fk_gap = 1; /* no room (a picture is not tested yet, or the queue is full): this frame has no picture */
        return;
    }
    if (old && gpuCmdBufOffset != 0) {
        C3D_FrameSplit(0);
        s_gx_entries++;
    }
    if (old) {
        s_gx_entries++;
    }
    u64 t0 = svcGetSystemTick();
    u8* cur = s_fk[s_fk_q % FK_RING];
    GSPGPU_InvalidateDataCache(cur, FK_BYTES);
    GX_DisplayTransfer((u32*)s_screen->frameBuf.colorBuf, GX_BUFFER_DIM(240, 400), (u32*)cur,
                       GX_BUFFER_DIM(240, 400), /* the output dimension is the unscaled one: the engine halves it (120x200) */
                       GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |
                           GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGB8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565) |
                           GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_XY));
    s_fk_pend[s_fk_np++] = (FkPend){seq, s_fk_gap};
    s_fk_gap = 0;
    s_fk_q++;
    s_fk_last_seq = seq;
    s_fk_xfer_us += (u32)((svcGetSystemTick() - t0) / (SYSCLOCK_ARM11 / 1000000u));
}

/* One finished picture (ring slot sl) joins the run and is tested against the two before it. */
static void fk_test(u32 sl, u32 gap) {
    if (gap) {
        s_fk_run = 0; /* a present between the pictures queued none: not a run of frames */
    }
    u8* cur = s_fk[sl];
    GSPGPU_InvalidateDataCache(cur, FK_BYTES); /* the GPU wrote it */
    u64 t1 = svcGetSystemTick();
    const u32 us = SYSCLOCK_ARM11 / 1000000u;
    s_fk_hist[0] = s_fk_hist[1];
    s_fk_hist[1] = s_fk_hist[2];
    s_fk_hist[2] = sl;
    s_fk_n++;
    s_fk_run++;
    if (s_fk_run >= 3) { /* pictures k-1, k, k+1 = the three last ones */
        const u8* a = s_fk[s_fk_hist[0]];
        const u8* b = s_fk[s_fk_hist[1]];
        const u8* c = cur;
        u32 cnt = 0, x0 = 999, y0 = 999, x1 = 0, y1 = 0;
        for (u32 i = 0; i < FK_W * FK_H; i++, a += 2, b += 2, c += 2) {
            if ((i & 3) == 0) { /* four pixels are 8 bytes: two words; picture k equal to k-1 there: no spike pixel */
                const u32 *wa = (const u32*)a, *wb = (const u32*)b;
                if (wa[0] == wb[0] && wa[1] == wb[1]) {
                    i += 3;
                    a += 6;
                    b += 6;
                    c += 6;
                    continue;
                }
            }
            if (fk_d(b, a) > FK_T && fk_d(b, c) > FK_T && fk_d(c, a) <= FK_T2) {
                u32 x = i / FK_W, y = FK_W - 1 - i % FK_W; /* upright coordinates, 200x120 */
                cnt++;
                s_fk_mask[i] = 1;
                x0 = x < x0 ? x : x0;
                x1 = x > x1 ? x : x1;
                y0 = y < y0 ? y : y0;
                y1 = y > y1 ? y : y1;
            }
        }
        /* A triangle is solid; a one-pixel jitter of a moving edge (a walk in gor_01: 50 to 250 spike pixels per frame)
         * is thin. Solid pixel: a spike pixel whose four neighbours are spike pixels too. */
        u32 solid = 0;
        if (cnt > FK_M) {
            for (u32 i = FK_W; i < FK_W * (FK_H - 1); i++) {
                solid += s_fk_mask[i] && s_fk_mask[i - 1] && s_fk_mask[i + 1] && s_fk_mask[i - FK_W] && s_fk_mask[i + FK_W];
            }
        }
        if (cnt != 0) {
            memset(s_fk_mask, 0, sizeof(s_fk_mask));
        }
        if (solid > s_fk_solid && s_fk_n - 1 < FK_WARM) {
            s_fk_warm++; /* the map load and its fade-in (bars, HUD) change the picture in jumps: not counted */
        } else if (solid > s_fk_solid) {
            s_fk_spikes++;
            u32 k = s_fk_n - 1; /* picture k is the one before the latest */
            if (s_fk_log_n < 40 && (s_fk_last_log == 0 || k - s_fk_last_log >= 30)) {
                s_fk_log_n++;
                s_fk_last_log = k;
                PLOG_I("flkeye: spike frame %lu: %lu pixels, bbox %lu,%lu-%lu,%lu (of 200x120, %lu solid)", (unsigned long)k,
                       (unsigned long)cnt, (unsigned long)x0, (unsigned long)y0, (unsigned long)x1, (unsigned long)y1,
                       (unsigned long)solid);
            }
            if (s_fk_sets < FK_SETS) {
                char path[64];
                const u8* im[3] = {s_fk[s_fk_hist[0]], s_fk[s_fk_hist[1]], cur};
                for (int j = 0; j < 3; j++) {
                    snprintf(path, sizeof(path), "flkeye/s%02lu_f%lu_%d.ppm", (unsigned long)s_fk_sets, (unsigned long)k, j);
                    fk_save(im[j], path);
                }
                s_fk_sets++;
            }
        }
    }
    s_fk_test_us += (u32)((svcGetSystemTick() - t1) / us);
    if (s_fk_n % s_flkeye == 0) {
        PLOG_I("flkeye: frames %lu, spikes %lu, cost %lu us/frame (queue %lu, test %lu; warm-up spikes %lu)",
               (unsigned long)s_fk_n, (unsigned long)s_fk_spikes,
               (unsigned long)((s_fk_xfer_us + s_fk_test_us) / s_flkeye), (unsigned long)(s_fk_xfer_us / s_flkeye),
               (unsigned long)(s_fk_test_us / s_flkeye), (unsigned long)s_fk_warm);
        s_fk_xfer_us = s_fk_test_us = 0;
    }
}

/* Render thread, the end of every record. */
static void flkeye_frame(u32 present, u32 seq) {
    if (present && s_fk_last_seq != seq) {
        s_fk_gap = 1; /* this present queued no picture (old path, stereo) */
    }
    u32 done = __atomic_load_n(&s_gpu_done_seq, __ATOMIC_ACQUIRE);
    u32 i = 0;
    while (i < s_fk_np && (s32)(done - s_fk_pend[i].seq) >= 0) {
        fk_test((s_fk_q - s_fk_np + i) % FK_RING, s_fk_pend[i].gap);
        i++;
    }
    if (i != 0) {
        for (u32 j = i; j < s_fk_np; j++) {
            s_fk_pend[j - i] = s_fk_pend[j];
        }
        s_fk_np -= i;
    }
}

/* ---- Screenshots (switch shots=N: every Nth frame to shots/NNNNN.ppm) ---- */

/* Decides at each present whether this frame is captured; the capture
 * itself copies the EFB right after the frame is submitted, behind its commands. */
static int s_shot_rel;         /* switch warprel: shot numbers and shotfrom count game frames after the map= warp */
static u32 s_shot_base;        /* the game frame (s_frame_counter) of the warp, 0 before it */

/* The map= warp has begun (game/vi.c, game thread): with `warprel`, a shot's number is its game frame minus this one. */
void plat_gpu_shot_warp(void) {
    __atomic_store_n(&s_shot_base, s_frame_counter, __ATOMIC_RELEASE);
}

static void take_shot(const Record* r) {
    static u32 frame;
    frame++;
    if (s_shot_rel) { /* the record's game frame, not the render thread's count of presents: the warp is a game-thread event */
        u32 base = __atomic_load_n(&s_shot_base, __ATOMIC_ACQUIRE);
        if (base == 0 || r->frame <= base) {
            return;
        }
        frame = r->frame - base;
    }
    if (frame < s_shots_from || frame % s_shots_every != 0 || s_shots_left == 0) {
        return;
    }
    s_shots_left--;
    s_shot_due = frame;
}

void plat_gpu_shot(const char* path) {
    if (__atomic_load_n(&s_named_shot, __ATOMIC_ACQUIRE)) {
        return; /* the last one is not taken yet */
    }
    snprintf(s_named_path, sizeof(s_named_path), "%s", path);
    __atomic_store_n(&s_named_shot, 1, __ATOMIC_RELEASE);
}

/* At submit (recording thread): the request goes with the next record that presents, not with whichever record
 * the render thread replays next, so the picture is the same frame however far the replay lags. */
static void shot_attach(Record* r) {
    r->shot = 0;
    if (r->present && __atomic_load_n(&s_named_shot, __ATOMIC_ACQUIRE)) {
        memcpy(r->shot_path, s_named_path, sizeof(r->shot_path));
        r->shot = 1;
        __atomic_store_n(&s_named_shot, 0, __ATOMIC_RELEASE);
    }
}

/* Switch gxdepthshot (debug only): the EFB's depth buffer next to each shot,
 * as <shot>.dep: "DEP1 608 480\n" and one little-endian word per pixel, rows
 * top to bottom (D24S8: the depth is the low 24 bits). Copied to linear
 * memory by the GPU like the colour (a CPU read of VRAM can miss what the
 * GPU drew). */
static void capture_depth(u32* buf, const char* path) {
    char dpath[56];
    size_t n = strlen(path);
    if (n < 4 || n + 1 > sizeof(dpath)) {
        return;
    }
    memcpy(dpath, path, n - 4);
    memcpy(dpath + n - 4, ".dep", 5);
    /* the allocated rows only (efbpack); D24 (efbpack=2) as 3-byte pixels, the word's top byte (stencil) 0 */
    const u32 dbpp = s_depth24 ? 3 : 4, tf = s_depth24 ? GX_TRANSFER_FMT_RGB8 : GX_TRANSFER_FMT_RGBA8;
    const u32 bytes = TARGET_W * s_win_rows * dbpp;
    const u32 dim = GX_BUFFER_DIM(TARGET_W, s_win_rows);
    const u8* b8 = (const u8*)buf;
    GSPGPU_InvalidateDataCache(buf, bytes);
    if (!plat_gpu_xfer_sync(0, (u32*)((u8*)s_efb->frameBuf.depthBuf + s_win_m0 * TARGET_W * dbpp), dim, buf, dim, 0,
                            GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |
                                GX_TRANSFER_IN_FORMAT(tf) | GX_TRANSFER_OUT_FORMAT(tf) |
                                GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))) {
        return; /* a GPU reset came first */
    }
    GSPGPU_InvalidateDataCache(buf, bytes);
    u8* out = malloc(16 + 608 * 480 * 4);
    if (out == NULL) {
        return;
    }
    size_t out_n = (size_t)sprintf((char*)out, "DEP1 608 480\n");
    static u32 row[608];
    for (int y = 0; y < 480; y++) {
        for (int x = 0; x < 608; x++) {
            float tx, ty, tw, th;
            efb_to_target_rect((float)x, (float)y, 1, 1, &tx, &ty, &tw, &th);
            u32 px = (u32)tx, py = (u32)TARGET_H - 1 - (u32)ty - s_win_m0;
            if (s_depth24) {
                const u8* q = b8 + (py * TARGET_W + px) * 3;
                row[x] = (u32)q[0] | (u32)q[1] << 8 | (u32)q[2] << 16;
            } else {
                row[x] = buf[py * TARGET_W + px];
            }
        }
        memcpy(out + out_n, row, sizeof(row));
        out_n += sizeof(row);
    }
    plat_sd_write_file_own(dpath, out, out_n, 0);
}

/* The EFB (608x480, as the game drew it) to a PPM file. */
static void capture_efb(const Record* r, const char* path) {
    /* The file is built in memory and queued to the SD service (core 1): this thread makes no SD call. */
    u8* out = malloc(16 + 608 * 480 * 3);
    size_t out_n = 0;
    if (out == NULL) {
        return;
    }
    /* The GPU copies the EFB to linear memory first: a CPU read of VRAM can
     * miss what the GPU drew (Azahar keeps rendered surfaces on the host GPU
     * until a GPU transfer reads them). */
    const u32 bytes = TARGET_W * s_win_rows * 4; /* the allocated rows (efbpack) */
    u32* buf = (u32*)linearAlloc(bytes); /* held for this shot only: freed below, when the pixels are copied out */
    if (buf == NULL) {
        free(out);
        PLOG_W("shot %s: no linear memory for %lu KiB (linear free %lu KiB)", path, (unsigned long)(bytes >> 10),
               (unsigned long)(linearSpaceFree() >> 10));
        return;
    }
    GSPGPU_InvalidateDataCache(buf, bytes);
    const u32 dim = GX_BUFFER_DIM(TARGET_W, s_win_rows);
    if (!plat_gpu_xfer_sync(0, (u32*)((u8*)s_efb->frameBuf.colorBuf + s_win_m0 * TARGET_W * 4), dim, buf, dim, 0,
                            GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |
                                GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |
                                GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))) {
        free(out);
        linearFree(buf); /* a GPU reset came first */
        return;
    }
    GSPGPU_InvalidateDataCache(buf, bytes);
    out_n = (size_t)sprintf((char*)out, "P6\n608 480\n255\n");
    static u8 row[608 * 3];
    for (int y = 0; y < 480; y++) {
        for (int x = 0; x < 608; x++) {
            float tx, ty, tw, th;
            efb_to_target_rect((float)x, (float)y, 1, 1, &tx, &ty, &tw, &th);
            u32 px = (u32)tx, py = (u32)TARGET_H - 1 - (u32)ty - s_win_m0;
            u32 v = buf[py * TARGET_W + px]; /* untiled by the transfer; RGBA8: R in the top byte */
            row[x * 3 + 0] = (u8)(v >> 24);
            row[x * 3 + 1] = (u8)(v >> 16);
            row[x * 3 + 2] = (u8)(v >> 8);
        }
        memcpy(out + out_n, row, sizeof(row));
        out_n += sizeof(row);
    }
    plat_sd_write_file_own(path, out, out_n, 0);
    if (s_depth_shots) {
        capture_depth(buf, path);
    }
    linearFree(buf);
    /* through plat_log_always: in retail mode too, the line tells a runner the shot is queued (determ_ab.py) */
    plat_log_always("shot %s: this record %lu bytes %lu vertices; %lu draws, %lu vertices, %lu states, %lu record bytes, %lu segments", path,
           (unsigned long)r->used, (unsigned long)r->nverts,
           (unsigned long)s_stats.draws, (unsigned long)s_stats.vertices, (unsigned long)s_stats.state_changes,
           (unsigned long)s_stats.record_bytes, (unsigned long)s_stats.segments);
}

/* ---- Self-test (switch gputest): orientation pattern ---- */

static void gpu_selftest(void) {
    PlatGpuState st;
    memset(&st, 0, sizeof(st));
    st.num_stages = 1;
    st.stages[0].src_rgb = 0x0; /* primary color */
    st.stages[0].src_alpha = 0x0;
    st.stages[0].func_rgb = 0;
    st.stages[0].func_alpha = 0;
    st.color_write = 0xF;
    st.depth_func = 1;
    st.scissor_x1 = 608;
    st.scissor_y1 = 480;
    st.viewport_w = 608;
    st.viewport_h = 480;
    st.depth_far = 1;
    for (int frame = 0; frame < 30; frame++) {
        plat_gpu_clear(0, 0, 608, 480, 0xFF404040u, 0xFFFFFF, 1, 1);
        plat_gpu_set_state(&st);
        /* quads: red top-left, green top-right, blue bottom-left (EFB) */
        const struct {
            float x0, y0, x1, y1;
            u32 rgba;
        } q[3] = {{-1, 1, -0.5f, 0.5f, 0xFF0000FFu}, {0.5f, 1, 1, 0.5f, 0xFF00FF00u}, {-1, -0.5f, -0.5f, -1, 0xFFFF0000u}};
        for (int i = 0; i < 3; i++) {
            PlatGpuVertex* v = plat_gpu_alloc_vertices(6);
            float xs[6] = {q[i].x0, q[i].x1, q[i].x1, q[i].x0, q[i].x1, q[i].x0};
            float ys[6] = {q[i].y0, q[i].y0, q[i].y1, q[i].y0, q[i].y1, q[i].y1};
            for (int k = 0; k < 6; k++) {
                memset(&v[k], 0, sizeof(v[k]));
                v[k].pos[0] = xs[k];
                v[k].pos[1] = ys[k];
                v[k].pos[2] = -0.5f;
                v[k].pos[3] = 1;
                memcpy(v[k].color, &q[i].rgba, 4);
            }
            plat_gpu_draw(v, 6);
        }
        plat_gpu_frame_end(608, 480);
    }
    plat_gpu_sync();
    PLOG_I("gputest: done (rot=%d)", s_rot);
}

/* ---- Init ---- */

/* Crash screen: no wait_idle (the render thread may be what crashed); the
 * render thread parks instead of touching citro3d again. */
static void gpu_abort(void) {
    s_apt_off = 1; /* the hooks stay in libctru's list, inert */
    s_dead = 1;
    /* No C3D_Fini and no gfxExit: C3D_Fini waits for the GX queue (C3Di_WaitAndClearQueue(-1)), which never
     * ends on a hung GPU, so the crash screen never came up. The crash screen draws with the CPU into the
     * libctru frame buffers instead. The queue is unbound so that a frame still in flight cannot swap the
     * screens again after the crash screen is up. */
    GX_BindQueue(NULL);
}

/* ---- Exit: the GPU back to the system (docs/PORT_3DS_EXIT_ROOTCAUSE.md E3-E7) ----
 * Every exit ends in the exit controller (plat/exitctl.c); these are its GPU steps, one function per state, each
 * bounded by the controller (a helper thread and a tick poll, never an interrupt or a timer that may not fire). The
 * functions named exitgpu_* are the only ones in this file that call a GPU or GSP teardown primitive (GSPGPU reset,
 * C3D_Fini, gfxExit): tools/port3ds/lint_sanity.py rule "exitprim" allows them by that prefix.
 * Order: E3 plat_gpu_stop_threads (the render thread finishes its record and leaves), E4 exitgpu_close (no new GPU or
 * GSP call from any thread: plat_gpu_closed), E5 exitgpu_idle (polled), E6 exitgpu_reset (only when the controller
 * allows it: this process owns the GPU), E7 exitgpu_release (C3D_Fini only after a proven idle GPU, else the GX queue
 * is unbound; then gfxExit, whose gspExit releases the GSP right). */
volatile int plat_gpu_closed; /* E4: set once; every GPU entry point returns at once after it */
static int s_gfx_up; /* gfxInitDefault ran in plat_gpu_init and no gfxExit since */
static volatile int s_gsp_inflight; /* GSP calls the exit makes right now: rule 3, the process does not end while > 0 */

int plat_gpu_left_render(void) { return s_thread != NULL; }
int plat_gpu_is_closed(void) { return __atomic_load_n(&plat_gpu_closed, __ATOMIC_ACQUIRE) != 0; }
int plat_gpu_exit_inflight(void) { return __atomic_load_n(&s_gsp_inflight, __ATOMIC_ACQUIRE); }

/* E1, an exit that begins while the app is suspended (the HOME Menu's Close, an applet, sleep). The GPU right is gone, so no
 * fence will ever be reached: the records the render thread drops (render_gate, ONEXIT) never raise the done sequence, and
 * every thread inside gpu_fence_wait or wait_idle (the game thread in plat_gpu_sync, the decode thread at a frame end)
 * waited for plat_gpu_closed, which E4 sets after E3 joined them: E2 and E3 each ran out their 1500 ms and the decode thread
 * (core 2) was still alive when the process ended (console 2026-12-05: kernel prefetch abort on core 2 after HOME, Close).
 * Opening the fences first lets those threads leave their waits at once; the render thread (not s_dead: it must still
 * return from its loop) drops what is left. The full close stays at E4. */
void exitgpu_open_fences(void) {
    __atomic_store_n(&s_apt_discard, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&plat_gpu_closed, 1, __ATOMIC_RELEASE);
    LightEvent_Signal(&s_fence_ev);
}

/* After E4: the render thread, if E3 left it, once more (it parks for good when s_dead is set, so this mostly reports). */
int plat_gpu_rejoin_threads(uint32_t ms, char* names, size_t cap) {
    int still = 0;
    size_t k = names != NULL ? strlen(names) : 0;
    if (s_thread != NULL && threadGetCurrent() != s_thread) {
        if (threadJoin(s_thread, (u64)ms * 1000000ULL) == 0) {
            threadFree(s_thread);
            s_thread = NULL;
        } else {
            still++;
            if (names != NULL && k + 8 < cap) {
                k += (size_t)snprintf(names + k, cap - k, "%srender", k ? " " : "");
            }
        }
    }
    if (s_gp_thread != NULL) {
        if (threadJoin(s_gp_thread, 0) == 0) {
            threadFree(s_gp_thread);
            s_gp_thread = NULL;
        } else {
            still++;
            if (names != NULL && k + 8 < cap) {
                k += (size_t)snprintf(names + k, cap - k, "%sgpprof", k ? " " : "");
            }
        }
    }
    return still;
}

/* E4. The render thread is parked or gone (E3). Nothing after this starts a GPU or GSP call from the app's side. */
void exitgpu_close(void) {
    __atomic_store_n(&s_apt_off, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&s_apt_discard, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&s_dead, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&plat_gpu_closed, 1, __ATOMIC_RELEASE);
    LightEvent_Signal(&s_fence_ev); /* a fence wait that sleeps looks at the flag now */
}

/* E5, one poll (a tick-bounded wait of 2 ms inside): 1 when libctru's GX queue is idle, gxsubmit's queue made its
 * swaps, and every submitted record is done on the GPU. *done and *sub: the fence sequence numbers, for the record. */
int exitgpu_idle(u32* done, u32* sub) {
    u32 d = __atomic_load_n(&s_gpu_done_seq, __ATOMIC_ACQUIRE), sb = __atomic_load_n(&s_submit_seq, __ATOMIC_ACQUIRE);
    if (done != NULL) {
        *done = d;
    }
    if (sub != NULL) {
        *sub = sb;
    }
    int idle = gxCmdQueueWait(NULL, 2000000LL) != 0;
    if (s_ns && __atomic_load_n(&s_ns_dones, __ATOMIC_ACQUIRE) != __atomic_load_n(&s_ns_runs, __ATOMIC_ACQUIRE)) {
        idle = 0;
    }
    /* The fence numbers say record S-1 is done when the render thread is past S, so a synced exit shows done = submitted - 1:
     * they are for the record only. The render thread idle (nothing it started is unfinished) and the queues idle are
     * the test. */
    if (__atomic_load_n(&s_busy, __ATOMIC_ACQUIRE) && s_thread != NULL) {
        idle = 0;
    }
    return idle;
}

/* E6, on a helper thread of the controller. The queue is stopped, not interrupted by hand: E7 unbinds it and nobody
 * waits on it again (the synthetic interrupt of gpureset_core races libctru's GSP event thread). The caller has
 * checked gpuown_can_reset(). */
Result exitgpu_reset(void) {
    __atomic_fetch_add(&s_gsp_inflight, 1, __ATOMIC_ACQ_REL);
    gxCmdQueueStop(NULL);
    Result rc = GSPGPU_ResetGpuCore();
    __atomic_fetch_sub(&s_gsp_inflight, 1, __ATOMIC_ACQ_REL);
    return rc;
}

/* The in-game hang recovery (gpu_reset_try): the queue is ended and given the interrupt it will not get (gpureset.c),
 * and the render thread rebuilds citro3d. Not an exit; it sits here because it is a GPU reset. */
Result exitgpu_hang_reset(void) { return gpureset_core(); }

static volatile int s_fini_done;
static void exitgpu_fini_main(void* arg) {
    (void)arg;
    C3D_Fini();
    __atomic_store_n(&s_fini_done, 1, __ATOMIC_RELEASE);
}

/* E7, on a helper thread of the controller. c3d_fini: only after E5 proved the GPU idle (C3D_Fini waits for the GX
 * queue with an interrupt that a hung or reset GPU never gives). Else the queue is unbound. Then gfxExit. */
void exitgpu_release(int c3d_fini) {
    plat_vblank_stop(); /* no GSP user thread may run past gspExit (a no-op after E4) */
    __atomic_fetch_add(&s_gsp_inflight, 1, __ATOMIC_ACQ_REL);
    if (c3d_fini) {
        C3D_Fini();
    } else {
        GX_BindQueue(NULL);
    }
    if (s_gfx_up) {
        s_gfx_up = 0;
        gfxExit(); /* gspExit: interrupt queue unregistered, GSP right released */
    }
    __atomic_fetch_sub(&s_gsp_inflight, 1, __ATOMIC_ACQ_REL);
}

/* Exit path (E3): the render thread (and the debug sampler) end and are joined, bounded. A render thread stuck inside
 * a hung GPU wait stays (it is listed by the exit report; plat_gpu_closed fences it off). */
void plat_gpu_stop_threads(void) {
    if (s_thread == NULL && s_gp_thread == NULL) {
        return;
    }
    __atomic_store_n(&s_render_quit, 1, __ATOMIC_RELEASE);
    LightEvent_Signal(&s_submit);
    if (s_thread != NULL && threadGetCurrent() != s_thread &&
        threadJoin(s_thread, (u64)plat_exit_clamp_ms(1500) * 1000000ULL) == 0) {
        threadFree(s_thread);
        s_thread = NULL;
    }
    if (s_gp_thread != NULL && threadJoin(s_gp_thread, (u64)plat_exit_clamp_ms(500) * 1000000ULL) == 0) {
        threadFree(s_gp_thread);
        s_gp_thread = NULL;
    }
    if (s_thread != NULL || s_gp_thread != NULL) {
        plat_exit_note_left_thread(); /* a render thread stuck in a hung GPU wait: the exit goes on as a recovery */
    }
}

/* The message screen (a boot error with the console on the top screen) needs citro3d and gfx down while the process
 * goes on: the same E4-E7 steps, synchronously, with the same polls. Not an exit. */
static void exitgpu_shutdown_for_screen(void) {
    plat_gpu_stop_threads();
    exitgpu_close();
    plat_vblank_stop();
    u64 t0 = svcGetSystemTick();
    u32 d, sb;
    while (!exitgpu_idle(&d, &sb) && svcGetSystemTick() - t0 < SYSCLOCK_ARM11 / 2) {
    }
    exitgpu_release(exitgpu_idle(&d, &sb));
}

static void gpu_reset_log(int level, const char* text, void* user) {
    (void)user;
    if (level == 0) {
        PLOG_E("%s", text);
    } else if (level == 1) {
        PLOG_W("%s", text);
    } else {
        PLOG_I("%s", text);
    }
}

/* gpuplace (memplace.c, before packing): the renderer's placements that register late are budgeted now. The
 * frame list exists only with gxchunk; its size is oh_init's (2 x gxonehopkb). */
void plat_gpu_place_manifest(void) {
    if (plat_switch_int("gxchunk", plat_path_sp()) != 0) {
        u32 kb = (u32)plat_switch_int("gxonehopkb", 512);
        if (kb < 64 || kb > 4096) {
            kb = 512;
        }
        int h = plat_place_reserve("gx frame list", 2u * kb * 1024u, 16,
                                   PLAT_PREFS(PLAT_TIER_QTM, PLAT_TIER_LINEAR, PLAT_TIER_HEAP), PLAT_PF_GPU_READ);
        plat_place_priority(h, 1);
    }
}

int plat_vsh_stride_old; /* switch vstrideold, see gpu.h */

/* ---- Run-time change of the resolution mode (Options "Resolution"; docs/PORT_3DS_QTM.md, "VRAM table") ----
 * The EFB sits in fixed zones of the VRAM table (efb_pack_create), so a mode change moves nothing but the rows of the
 * EFB inside them. Between two frames (the recording thread, at the end of plat_gpu_frame_end): the GPU is idle
 * (plat_gpu_sync); the mode's sizes are set (res_set); the table is built again and the texture tier gives back the
 * arenas that changed, textures to their linear copies, epoch bumped, as the copy-target take-back
 * (vramtex.c plat_vt_tier_changed); the EFB target is bound again in place and cleared; stereo drops its resources
 * (their sizes follow the EFB); the encoded state blocks (the viewport and scissor words) are encoded again. GC Wide
 * needs more rows than the zones hold: from and to it a change applies after Reboot Game. */
static int s_live;               /* the EFB zones of the table exist (the layout can change at run time) */
static int s_resmode_req = -1;   /* the mode asked for (any thread), -1 none */
static u32 s_flip_at[4];         /* switch resmodeflip=F1,F2,..: Debug mode, GC Native <-> Performance at game frame Fn after the warp */
static int s_flip_n, s_flip_i;

static void stereo_info(StereoInit* si) {
    *si = (StereoInit){s_efb, s_screen, &s_attr, s_uloc_rot0, s_uloc_rot1, SCREEN_TRANSFER_FLAGS, efb_point, TARGET_H, REGION_H,
                       (int)s_win_m0, (int)s_win_rows, s_depth24, TARGET_W, VIEW_H, REGION_W,
                       -s_wide_pad, 608.0f + 2.0f * s_wide_pad};
}

static int resmode_fits(int mode) {
    if (!s_live || mode < 0 || mode > 4) {
        return 0;
    }
    if (mode == PLAT_OPT_RES_FAST && s_resmode != PLAT_OPT_RES_FAST && s_flip_n == 0) {
        /* Entering Performance at run time is not pixel-identical to a boot in it yet (Azahar gor_01: about 180 edge
         * pixels of 292K differ, geometry right; leaving it is identical): it applies after Reboot Game. The Debug
         * switch resmodeflip still tests it. */
        return 0;
    }
    u32 cs, ds, m0;
    return efb_layout(mode, &cs, &ds, &m0);
}

/* 1 when the mode applies at run time (from the next frame's end), 0 when it needs Reboot Game. */
int plat_gpu_resmode_request(int mode) {
    if (mode == s_resmode) {
        __atomic_store_n(&s_resmode_req, -1, __ATOMIC_RELEASE);
        return 1;
    }
    if (!resmode_fits(mode)) {
        return 0;
    }
    __atomic_store_n(&s_resmode_req, mode, __ATOMIC_RELEASE);
    return 1;
}

int plat_gpu_resmode_needs_reboot(int mode) { return mode != s_resmode && !resmode_fits(mode); }

static void resmode_apply(int mode) {
    if (mode == s_resmode || !resmode_fits(mode)) {
        return;
    }
    static const char* const k_names[] = {"GC Native", "GC Wide", "3DS Native", "3DS Wide", "Performance"};
    PLOG_I("gpu: resmode %d (%s) -> %d (%s): VRAM re-layout after game frame %lu", s_resmode, k_names[s_resmode], mode,
           k_names[mode], (unsigned long)s_frame_counter);
    plat_gpu_sync(); /* nothing of the old EFB is in flight */
    res_set(mode);
    u32 cs, ds, m0;
    efb_layout(mode, &cs, &ds, &m0);
    s_vfixed.efb_color_bytes = cs;
    s_vfixed.efb_depth_bytes = ds;
    plat_vtable_build(&s_vfixed); /* the arenas of the new rows (logs the table) */
    plat_vt_tier_changed();       /* textures out of the arenas that changed; the GPU is idle before and after */
    plat_gpu_sync();
    efb_bind();
    efb_tex_set();
    StereoInit si;
    stereo_info(&si);
    stereo_geometry(&si);
    if (s_one) {
        for (int c = 0; c < ONE_CLS; c++) {
            plat_gpu_one_reset(c); /* the pixel blocks hold the old viewport and scissor words */
        }
    }
    s_ns_synced = 0; /* the next record takes citro3d's path and sends its state whole */
    s_ns_bok = 0;    /* gxsubmit's head (frame buffer, viewport), present and clear blocks hold the old geometry: captured again */
    C3D_RenderTargetClear(s_screen, C3D_CLEAR_COLOR, 0, 0); /* the bars of the new mode are black */
    PLOG_I("gpu: resmode %d (%s): EFB %dx%d, colour %lu KB, depth %lu KB, game EFB rendered at %dx%d", s_resmode,
           k_names[s_resmode], TARGET_W, TARGET_H, (unsigned long)(cs >> 10), (unsigned long)(ds >> 10),
           (int)((608 + 2 * s_wide_pad) * s_nk_x), (int)(480 * s_nk_y));
}

static void resmode_poll(void) {
    int want = __atomic_exchange_n(&s_resmode_req, -1, __ATOMIC_ACQ_REL);
    if (s_flip_i < s_flip_n) {
        u32 base = __atomic_load_n(&s_shot_base, __ATOMIC_ACQUIRE);
        u32 rel = s_shot_rel ? s_frame_counter - base : s_frame_counter; /* warprel: game frames after the map= warp */
        if ((!s_shot_rel || base != 0) && rel >= s_flip_at[s_flip_i]) {
            s_flip_i++;
            want = s_resmode == PLAT_OPT_RES_FAST ? PLAT_OPT_RES_GC : PLAT_OPT_RES_FAST;
        }
    }
    if (want >= 0) {
        resmode_apply(want);
    }
}

void plat_gpu_init(void) {
    s_bw_every = (u32)plat_switch_int("texbw", 0);
    plat_owner_init();
    plat_vsh_stride_old = plat_switch_int("vstrideold", 0) != 0;
    s_gpuclean = plat_switch_int("gpuclean", 0) != 0;
    s_gpustore = s_gpuclean || plat_switch_int("gpustore", 0) != 0;
    s_peekinval = plat_switch_int("peekinval", 0) != 0;
    s_finite_on = plat_switch_int("gpufinite", 1) != 0;
    if (s_gpustore) {
        PLOG_I("gpu: cleans before GPU reads by svcStoreProcessDataCache%s; peekinval %d",
               s_gpuclean ? ", one linear-heap store per record instead of citro3d's whole-heap GSP flush" : "",
               s_peekinval);
    }
    LightLock_Init(&s_tex_lock);
    LightEvent_Init(&s_submit, RESET_ONESHOT);
    LightEvent_Init(&s_done, RESET_STICKY);
    /* before C3D_Init: libctru calls the newest hook first, so this one runs
     * after citro3d's on restore and wake (see the APT section) */
    aptHook(&s_apt_last, apt_hook_last, NULL);
    gfxInitDefault();
    s_gfx_up = 1;
    gfxSet3D(false);
    /* A GPU hung by an earlier run stays hung across the process: its first command list would hang this one
     * too. Test it with a tiny list and reset it before citro3d starts. */
    gpureset_startup(500, gpu_reset_log, NULL);
    plat_console_init();
    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE * 8)) {
        plat_fatal("gpu: citro3d init failed");
    }
    aptHook(&s_apt_first, apt_hook_first, NULL); /* after C3D_Init: runs before citro3d's on suspend, sleep, exit */
    plat_set_gpu_shutdown(exitgpu_shutdown_for_screen);
    plat_set_gpu_abort(gpu_abort);
    plat_gpudump_init();
    pool_init(); /* before the heap fragments */
    s_rot = plat_switch_int("rot", 0) & 3;
    s_merge = plat_switch_int("gxmerge", 1) != 0;
    s_copy_full = plat_switch_int("copyfull", 1) != 0;
    s_efb608 = plat_switch_int("efb608", 0) != 0;
    /* the switch resmode wins over the option (test tools pin resmode=0) */
    s_resmode = plat_switch_int("resmode", -1);
    if (s_resmode < 0) {
        s_resmode = plat_opt_get(PLAT_OPT_KEY_RESMODE, PLAT_OPT_RES_GC);
    }
    if (s_resmode < 0 || s_resmode > 4 || (s_resmode && s_efb608)) {
        if (s_resmode) {
            PLOG_W("resmode=%d: GC Native (%s)", s_resmode, s_efb608 ? "efb608 is set" : "out of range");
        }
        s_resmode = PLAT_OPT_RES_GC;
    }
    s_fp.mode = s_resmode == PLAT_OPT_RES_GC_WIDE ? PLAT_OPT_RES_GC_WIDE : PLAT_OPT_RES_GC; /* the zones' size (efb_pack_create) */
    res_set(s_resmode);
    s_efbpack = s_efb608 ? 0 : plat_switch_int("efbpack", 0);
    if (s_efbpack < 0 || s_efbpack > 2) {
        s_efbpack = 0;
    }
    s_vtable = plat_vtable_wanted();
    if (s_vtable && s_efb608) {
        PLOG_W("vramtable: off (efb608 has no packed layout)");
        s_vtable = 0;
    }
    if (s_vtable) {
        if (s_efbpack != 2) {
            PLOG_I("vramtable=1: efbpack=2 assumed (was %d)", s_efbpack);
        }
        s_efbpack = 2;
    }
    if (s_efbpack && !efb_pack_create()) {
        s_efbpack = 0;
        if (s_vtable) {
            PLOG_W("vramtable: off (the packed EFB layout failed)");
            s_vtable = 0;
        }
    }
    if (!s_efbpack) {
        s_efb = C3D_RenderTargetCreate(TARGET_W, TARGET_H, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
        if (s_efb == NULL) {
            plat_fatal("gpu: no VRAM for the %dx%d EFB", TARGET_W, TARGET_H);
        }
        C3D_RenderTargetClear(s_efb, C3D_CLEAR_ALL, 0x000000FF, 0);
    }
    if (!C3D_TexInit(&s_blank_tex, 8, 8, GPU_RGBA8)) {
        plat_fatal("gpu: no memory for the blank texture");
    }
    memset(s_blank_tex.data, 0xFF, s_blank_tex.size);
    C3D_TexFlush(&s_blank_tex);
    if (!s_efbpack) {
        s_screen = C3D_RenderTargetCreate(240, 400, GPU_RB_RGB8, -1);
    }
    if (s_screen == NULL) {
        plat_fatal("gpu: no VRAM for the screen target");
    }
    C3D_RenderTargetClear(s_screen, C3D_CLEAR_COLOR, 0, 0);
    C3D_RenderTargetSetOutput(s_screen, GFX_TOP, GFX_LEFT, SCREEN_TRANSFER_FLAGS);
    if (s_efbpack) {
        /* the strip copies' scratch shares the screen target's memory (288000 bytes): it is used only before the
         * present, and copy_to_texture clears the screen target again after it */
        s_scratch_mem = s_screen->frameBuf.colorBuf;
        s_scratch_in_screen = 1;
    } else {
        /* the scratch target of the strip copies (bank A has room after the EFB and the screen) */
        s_scratch_mem = vramAllocAt(SCRATCH_BYTES, VRAM_ALLOC_A);
        if (s_scratch_mem == NULL) {
            s_scratch_mem = vramAlloc(SCRATCH_BYTES);
        }
    }
    PLOG_I("gpu: VRAM after the EFB, the screen and a %d KB copy scratch%s: %lu KB free, largest block %lu KB",
           SCRATCH_BYTES / 1024, s_scratch_in_screen ? " (in the screen target)" : "",
           (unsigned long)(vramSpaceFree() / 1024), (unsigned long)vram_largest_kb());
    efb_tex_set(); /* the EFB's colour buffer viewed as a texture, for EFB copies */
    StereoInit si;
    stereo_info(&si);

    s_dvlb = DVLB_ParseFile((u32*)gx_shbin, gx_shbin_size);
    shaderProgramInit(&s_prog);
    shaderProgramSetVsh(&s_prog, &s_dvlb->DVLE[0]);
    s_uloc_rot0 = shaderInstanceGetUniformLocation(s_prog.vertexShader, "rot0");
    s_uloc_rot1 = shaderInstanceGetUniformLocation(s_prog.vertexShader, "rot1");
    s_uloc_vsh = shaderInstanceGetUniformLocation(s_prog.vertexShader, "vsh");
    s_uloc_clip = shaderInstanceGetUniformLocation(s_prog.vertexShader, "clip");
    s_uloc_texrow = shaderInstanceGetUniformLocation(s_prog.vertexShader, "texrow");
    s_uloc_texsel = shaderInstanceGetUniformLocation(s_prog.vertexShader, "texsel");
    s_uloc_vscale = shaderInstanceGetUniformLocation(s_prog.vertexShader, "vscale");
    s_uloc_clrmix = shaderInstanceGetUniformLocation(s_prog.vertexShader, "clrmix");
    s_uloc_matclr = shaderInstanceGetUniformLocation(s_prog.vertexShader, "matclr");
    s_uloc_tgsrc = shaderInstanceGetUniformLocation(s_prog.vertexShader, "tgsrc");
    if (s_uloc_tgsrc < 0) {
        plat_fatal("gpu: the shader has no tgsrc uniform");
    }
    s_uloc_lit = shaderInstanceGetUniformLocation(s_prog.vertexShader, "lit");
    for (int u = 0; u < 3; u++) {
        static const char* const tgn[3] = {"tg0", "tg1", "tg2"};
        s_uloc_tg[u] = shaderInstanceGetUniformLocation(s_prog.vertexShader, tgn[u]);
        if (s_uloc_tg[u] >= 0) {
            C3D_BoolUnifSet(GPU_VERTEX_SHADER, s_uloc_tg[u], true); /* every unit works until a draw says otherwise */
        }
    }
    s_uloc_eyerow = shaderInstanceGetUniformLocation(s_prog.vertexShader, "eyerow");
    s_uloc_nrmrow = shaderInstanceGetUniformLocation(s_prog.vertexShader, "nrmrow");
    s_uloc_amb = shaderInstanceGetUniformLocation(s_prog.vertexShader, "amb");
    s_uloc_dmode = shaderInstanceGetUniformLocation(s_prog.vertexShader, "dmode");
    s_uloc_amode = shaderInstanceGetUniformLocation(s_prog.vertexShader, "amode");
    s_uloc_lpos = shaderInstanceGetUniformLocation(s_prog.vertexShader, "lpos");
    s_uloc_ldir = shaderInstanceGetUniformLocation(s_prog.vertexShader, "ldir");
    s_uloc_lcol = shaderInstanceGetUniformLocation(s_prog.vertexShader, "lcol");
    s_uloc_lka = shaderInstanceGetUniformLocation(s_prog.vertexShader, "lka");
    s_uloc_lkk = shaderInstanceGetUniformLocation(s_prog.vertexShader, "lkk");
    s_uloc_lcount = shaderInstanceGetUniformLocation(s_prog.vertexShader, "lcount");
    s_uloc_ambmix = shaderInstanceGetUniformLocation(s_prog.vertexShader, "ambmix");
    s_uloc_lsel = shaderInstanceGetUniformLocation(s_prog.vertexShader, "lsel");
    s_uloc_post = shaderInstanceGetUniformLocation(s_prog.vertexShader, "post");
    s_uloc_postf = shaderInstanceGetUniformLocation(s_prog.vertexShader, "postf");
    if (s_uloc_post < 0 || s_uloc_postf < 0) {
        plat_fatal("gpu: the shader has no post-transform uniforms");
    }
    /* the matrix palette (PlatGpuVshLight.lsel) indexes lpos, ldir, lcol, lka as one array */
    if (s_uloc_lpos >= 0 && (s_uloc_ldir != s_uloc_lpos + 8 || s_uloc_lcol != s_uloc_lpos + 16 ||
                             s_uloc_lka != s_uloc_lpos + 24 || s_uloc_lkk != s_uloc_lpos + 32)) {
        plat_fatal("gpu: the light uniforms are not contiguous (lpos %d ldir %d lcol %d lka %d)", s_uloc_lpos,
                   s_uloc_ldir, s_uloc_lcol, s_uloc_lka);
    }
    if (s_uloc_lit < 0 || s_uloc_eyerow < 0 || s_uloc_nrmrow < 0 || s_uloc_amb < 0 || s_uloc_dmode < 0 ||
        s_uloc_amode < 0 || s_uloc_lpos < 0 || s_uloc_ldir < 0 || s_uloc_lcol < 0 || s_uloc_lka < 0 ||
        s_uloc_lkk < 0 || s_uloc_lcount < 0 || s_uloc_ambmix < 0 || s_uloc_lsel < 0) {
        PLOG_W("gpu: the shader has no lighting uniforms: lit draws stay on the CPU");
        s_uloc_lit = -1;
    }
    /* C3D_BoolUnifSet takes the location (b0 is 0x68); b15 must stay unused */
    if (s_uloc_vsh < 0x68 || s_uloc_vsh >= 0x68 + 15 || s_uloc_clip < 0 || s_uloc_texrow < 0 || s_uloc_texsel < 0 ||
        s_uloc_vscale < 0 || s_uloc_clrmix < 0 || s_uloc_matclr < 0) {
        plat_fatal("gpu: shader uniforms missing (vsh %d clip %d texrow %d texsel %d)", s_uloc_vsh, s_uloc_clip,
                   s_uloc_texrow, s_uloc_texsel);
    }
    si.uloc_rot0 = s_uloc_rot0;
    si.uloc_rot1 = s_uloc_rot1;
    stereo_init(&si);
    /* gpuplace: the VRAM the fixed targets leave, less the copy targets' reserve (vramtexreserve, as vramtex), is the
     * VRAM tier's budget */
    if (s_vtable) {
        /* the fixed VRAM table: from here nothing allocates VRAM (copy targets, stereo and the texture tier take their
         * blocks from it); the memplace VRAM tier stays closed */
        stereo_vram_need(&s_vfixed.stereo_right_bytes, &s_vfixed.stereo_dtarget_bytes);
        if (plat_vtable_build(&s_vfixed)) {
            stereo_vram_set(plat_vtable_stereo(0), plat_vtable_stereo(1));
        } else {
            s_vtable = 0;
        }
    }
    if (!s_vtable) {
        u32 free_now = vramSpaceFree(), reserve = (u32)plat_switch_int("vramtexreserve", 512) << 10;
        plat_memplace_vram_open(free_now > reserve ? free_now - reserve : 0);
    }
    s_live = s_efbpack && s_vtable && s_fp.ok && plat_vtable_on();
    {
        char flip[48];
        if (plat_switch_value("resmodeflip", flip, sizeof(flip))) { /* Debug mode: GC Native <-> Performance at these game frames */
            for (const char* q = flip; *q != '\0' && s_flip_n < 4;) {
                char* end;
                unsigned long f = strtoul(q, &end, 10);
                if (end == q) {
                    break;
                }
                s_flip_at[s_flip_n++] = (u32)f;
                q = *end == ',' ? end + 1 : end;
            }
            PLOG_I("gpu: resmodeflip: %d flips, the first at game frame %lu%s", s_flip_n,
                   (unsigned long)(s_flip_n ? s_flip_at[0] : 0), s_live ? "" : " (not live: the EFB is not in the table)");
        }
    }
    AttrInfo_Init(&s_attr);
    AttrInfo_AddLoader(&s_attr, 0, GPU_FLOAT, 4);
    AttrInfo_AddLoader(&s_attr, 1, GPU_UNSIGNED_BYTE, 4);
    AttrInfo_AddLoader(&s_attr, 2, GPU_FLOAT, 2);
    AttrInfo_AddLoader(&s_attr, 3, GPU_FLOAT, 2);
    AttrInfo_AddLoader(&s_attr, 4, GPU_FLOAT, 2);

    for (int i = 0; i < 2; i++) {
        const u32 vb = ARENA_VERTICES * sizeof(PlatGpuVertex), ib = INDEX_ARENA * sizeof(u16);
        s_rec[i].data = plat_place_alloc(PLAT_PLACE_GX_RECORD, RECORD_BYTES, 64);
        s_rec[i].verts = linearMemAlign(PLAT_GPU_PADDED(vb), 0x80);
        /* linear unless place= moves it; the placement's budget has room for both tails (memplace.c) */
        s_rec[i].idx = plat_place_alloc(PLAT_PLACE_GX_INDEX, PLAT_GPU_PADDED(ib), 64);
        if (s_rec[i].data == NULL || s_rec[i].verts == NULL || s_rec[i].idx == NULL) {
            plat_fatal("gpu: no memory for frame records");
        }
        plat_gpu_pad_tail(s_rec[i].verts, vb);
        plat_gpu_pad_tail(s_rec[i].idx, ib);
    }
    memset(&s_last_state, 0xFF, sizeof(s_last_state));
    s_shots_every = (u32)plat_switch_int("shots", 0);
    s_flkeye = (u32)plat_switch_int("flkeye", 0);
    s_fk_solid = (u32)plat_switch_int("flkeyem", 11);
    s_shots_left = (u32)plat_switch_int("shotmax", 200);
    s_depth_shots = plat_switch_has("gxdepthshot");
    s_shot_rel = plat_switch_has("warprel");
    s_shots_from = (u32)plat_switch_int("shotfrom", 0); /* first presented frame a shot may be (shots=1: consecutive frames) */
    char dumpcopy[32];
    if (s_shots_every || plat_switch_value("gxdumpcopy", dumpcopy, sizeof(dumpcopy))) { /* its shots go there too */
        plat_sd_mkdir("shots");
    }
    s_threaded = !plat_switch_has("gxsync");
    s_flush_on_render = plat_switch_int("gxflushrender", 1) != 0;
    s_state_delta = plat_switch_int("gxstatedelta", 1) != 0;
    s_urow = plat_switch_int("gxurow", 1) != 0;
    s_sync_all = plat_switch_int("gpusyncall", 0) != 0;
    s_gpu_fence = plat_switch_int("gpufence", 1) != 0;
    s_direct = plat_switch_int("gxdirect", 1);
    s_onehop = plat_switch_int("gxonehop", 0);
    if (s_onehop < 0 || s_onehop > 2) {
        s_onehop = 0;
    }
    s_one = plat_switch_int("gxone", plat_path_sp());
    if (s_one < 0 || s_one > 2) {
        s_one = 0;
    }
    if (s_one) {
        if (one_init()) {
            s_onehop = 1; /* gxone builds on gxonehop=1 (its verify mode is gxone=2) */
        } else {
            s_one = 0;
        }
    }
    s_chunk = plat_switch_int("gxchunk", plat_path_sp());
    if (s_chunk < 0 || s_chunk > 2) {
        s_chunk = 0;
    }
    if (s_chunk && (s_one != 1 || !s_gpu_fence || plat_switch_has("gpudrawcut") || plat_switch_has("gpudrawskip"))) {
        PLOG_W("gxchunk: off (it needs gxone=1 and gpufence=1, and no gpudrawcut/gpudrawskip)");
        s_chunk = 0;
    }
    s_call = plat_switch_int("gxcall", 0);
    if (s_call < 0 || s_call > 2) {
        s_call = 0;
    }
    if (s_call && !s_chunk) {
        PLOG_W("gxcall: off (it needs gxchunk=1 or 2)");
        s_call = 0;
    }
    if (s_call == 2) {
        s_chunk = 2; /* the verify: gxchunk=2's register-file compare, the calls expanded on the CPU */
    }
    s_ckheld = plat_switch_int("gxckheld", 0) == 1 && s_chunk; /* temporary A/B (docs/PORT_3DS_KSLOW.md) */
    s_ma_wanted = plat_switch_int("mapgpu", 0) == 1 && s_chunk == 1 && s_one == 1;
    if (plat_switch_int("mapgpu", 0) != 0 && !s_ma_wanted) {
        PLOG_W("mapgpu: off (it needs gxone=1 and gxchunk=1)");
    }
    if (s_ma_wanted && s_call) {
        PLOG_W("mapgpu: off (not with gxcall)");
        s_ma_wanted = 0;
    }
    if (s_ma_wanted) {
        s_ckheld = 1; /* the chunk's head (layout block, cull word) is sent only when the GPU does not hold it */
    }
    if (s_onehop) {
        s_direct = 1; /* gxonehop implies gxdirect=1 (its verify mode is gxonehop=2) */
    }
    if (s_direct < 0 || s_direct > 2 || (s_direct && !direct_init())) {
        s_direct = 0;
    }
    if (s_onehop && (!s_direct || !oh_init())) {
        s_onehop = 0;
        if (s_direct && !dtab_alloc()) {
            s_direct = 0; /* gxonehop=1 had left the replay's tables out */
        }
    }
    if (!s_onehop && s_one) {
        PLOG_W("gxone: off (gxonehop could not start)");
        s_one = 0;
    }
    s_immfl = plat_switch_int("gximmfl", plat_path_sp());
    if (s_immfl < 0 || s_immfl > 2) {
        s_immfl = 0;
    }
    if (s_immfl && !s_chunk) {
        PLOG_W("gximmfl: off (it needs gxchunk=1 or 2)");
        s_immfl = 0;
    }
    if (s_chunk && (!s_one || !ck_init())) {
        s_chunk = 0;
        s_immfl = 0;
    }
    s_gxstereo = plat_switch_int("gxstereo", 0);
    if (s_gxstereo < 0 || s_gxstereo > 4) {
        s_gxstereo = 0;
    }
    if (s_gxstereo >= 3 && s_one != 1) {
        PLOG_W("gxstereo=%d: 1 (the tail start needs gxone=1)", s_gxstereo);
        s_gxstereo = 1;
    }
    if (s_gxstereo == 4 && (s_tv_a = malloc(sizeof(PicaModel))) != NULL && (s_tv_b = malloc(sizeof(PicaModel))) != NULL &&
        (s_tv_c = malloc(sizeof(PicaModel))) == NULL) {
        s_tv_a = NULL;
    }
    if (s_gxstereo == 4 && s_tv_a == NULL) {
        PLOG_W("gxstereo=4: 1 (no memory for the register models)");
        s_gxstereo = 1;
    }
    s_oh_markw = s_gxstereo >= 3 ? 640u + 3u * 64u + 2u * OH_CAPW + 64u : 640u;
    if (s_gxstereo && s_onehop != 1) {
        PLOG_W("gxstereo: off (it needs gxonehop=1, gxone=1 or gxchunk)");
        s_gxstereo = 0;
    }
    s_vshent = s_onehop == 1 && s_gxstereo < 3;
    s_ent_off[0] = VSH_ENTRY_ent0;
    s_ent_off[1] = VSH_ENTRY_ent1;
    s_ent_off[2] = VSH_ENTRY_ent3;
    s_ent_off[3] = VSH_ENTRY_ent7;
    PLOG_I("vsh entries at %u %u %u %u (%s)", (unsigned)s_ent_off[0], (unsigned)s_ent_off[1], (unsigned)s_ent_off[2],
           (unsigned)s_ent_off[3], s_vshent ? "in use" : "unused: main");
    if (s_gxstereo) {
        PLOG_I("gxstereo=%d: stereo marks %s", s_gxstereo,
               s_gxstereo == 2   ? "as gxstereo=0, counting what gxstereo=1 leaves out"
               : s_gxstereo == 3 ? "only in records started with 3D on, empty except the last (its tail start is written at the record's end)"
               : s_gxstereo == 4 ? "as gxstereo=1; the tail start is built beside and compared through the register model"
                                 : "only in records started with 3D on");
    }
    if (s_immfl) {
        PLOG_I("gximmfl=%d: immediate draws straight into the frame list%s", s_immfl,
               s_immfl == 2 ? ", their words compared with the old path's through the register model" : "");
    }
    s_ns = plat_switch_int("gxsubmit", plat_path_sp()); /* temporary A/B switch (docs/PORT_3DS_SWITCHES.md) */
    if (s_ns < 0 || s_ns > 2) {
        s_ns = 0;
    }
    if (s_ns && (s_one != 1 || !s_chunk || !s_gpu_fence)) {
        PLOG_W("gxsubmit=%d: ignored (it needs K: gxone=1 gxchunk=1, and gpufence=1)", s_ns);
        s_ns = 0;
    }
    if (s_ns) {
        /* citro3d's command buffer (C3D_Init's, linear): citro3d's own frames use the lower half; a native frame never
         * runs beside one of them on the GPU (the queue runs one at a time, ns_frame waits before it writes after one) */
        u32* cb = (u32*)__C3D_Context[5];
        u32 cbw = __C3D_Context[6];
        s_ns_nbw = (cbw / 4u) & ~3u;
        for (int i = 0; i < 2; i++) {
            s_nb[i] = cb != NULL && s_ns_nbw >= 16384u ? cb + cbw / 2u + (u32)i * s_ns_nbw : NULL;
        }
        s_ns_scr = malloc(NS_SCR_WORDS * 4u);
        if (s_ns == 2) {
            s_nsv_ma = malloc(sizeof(PicaModel));
            s_nsv_mb = malloc(sizeof(PicaModel));
            if (s_nsv_ma != NULL && s_nsv_mb != NULL) {
                pica_model_reset(s_nsv_ma);
                pica_model_reset(s_nsv_mb);
            }
        }
        if (s_nb[0] == NULL || s_nb[1] == NULL || s_ns_scr == NULL ||
            (s_ns == 2 && (s_nsv_ma == NULL || s_nsv_mb == NULL))) {
            PLOG_W("gxsubmit: no memory for the block lists (citro3d command buffer %lu words): off", (unsigned long)cbw);
            s_ns = 0;
        } else {
            s_nq.entries = s_nq_ent;
            s_nq.maxEntries = NS_QMAX;
            gxCmdQueueSetCallback(&s_nq, ns_on_finish, NULL);
            if (s_ns == 2) {
                plat_gpudump_list_hook = ns_list_hook;
            }
            PLOG_I("gxsubmit=%d: steady frames %s (fixed head, clear and present blocks; block lists 2 x %lu KB in the upper "
                   "half of citro3d's command buffer; the port's own GX queue of %lu entries)",
                   s_ns, s_ns == 1 ? "submitted without citro3d" : "built beside citro3d's and compared (register model)",
                   (unsigned long)(s_ns_nbw * 4u >> 10), (unsigned long)NS_QMAX);
        }
    }
    s_spgpu = plat_switch_int("spgpu", 0);
    if (s_spgpu && (s_ns != 1 || s_call || s_chunk == 2 || s_onehop != 1)) {
        PLOG_W("spgpu=%d: off (it needs gxsubmit=1, gxonehop=1, gxcall=0 and no gxchunk=2 verify)", s_spgpu);
        s_spgpu = 0;
    }
    if (s_spgpu && s_chunk) {
        s_ckheld = 1; /* the batch chunks' heads send the layout, scale rows and cull word only where they change */
    }
    if (s_spgpu) {
        PLOG_I("spgpu=%d: the EFB clear of a native frame as a memory fill when the quad would cover the whole window with "
               "exact values; only buffer 0's offset word when a draw changes the stream and keeps the layout", s_spgpu);
    }
    s_onelist = plat_switch_int("gxonelist", 0);
    if (s_onelist < 0 || s_onelist > 2) {
        s_onelist = 0;
    }
    if (s_onelist && (s_ns != 1 || s_call)) {
        PLOG_W("gxonelist=%d: off (it needs gxsubmit=1 and gxcall=0)", s_onelist);
        s_onelist = 0;
    }
    if (s_onelist) {
        PLOG_I("gxonelist=%d: a native frame is one command list (runs copied behind the block words, a framebuffer flush before a "
               "clear and before the present, no list end between)%s",
               s_onelist, s_onelist == 2 ? "; the record is cut once in the middle of the frame's words (streaming)" : "");
    }
    s_kick = plat_switch_int("gpukick", 0); /* temporary A/B switch (docs/PORT_3DS_SWITCHES.md) */
    if (s_kick < 0 || s_kick > 7 || s_ns != 1 || !s_chunk || s_call || s_onelist || !s_threaded || !s_gpu_fence) {
        if (s_kick != 0) {
            PLOG_W("gpukick=%d: off (it needs gxsubmit=1, gxchunk=1, gxcall=0, gxonelist=0, a render thread and gpufence=1)", s_kick);
        }
        s_kick = 0;
    }
    s_latefence = plat_switch_int("gxlatefence", 0) != 0; /* temporary A/B switch (docs/PORT_3DS_SWITCHES.md) */
    if (s_latefence && (!s_threaded || !s_gpu_fence || s_kick)) {
        PLOG_W("gxlatefence: off (it needs a render thread and gpufence=1, and no gpukick)");
        s_latefence = 0;
    }
    if (s_latefence) {
        PLOG_I("gxlatefence=1: the frame end hands the record over first and waits for the GPU after the texture and shader-group upkeep");
    }
    if (s_kick) {
        s_kick_fixed = 0;
        s_kick_first = s_kick == 2 ? 4096u : s_kick == 5 ? 512u : 1536u;
        s_kick_fixed = s_kick == 3 ? 6144u : s_kick == 4 ? 3072u : 0u;
        s_kick_max = (u32)plat_switch_int("gpukickmax", (int)s_kick_max);   /* debug: pieces a record */
        s_kick_first = (u32)plat_switch_int("gpukickfirst", (int)s_kick_first); /* debug: words of the first piece */
        PLOG_I("gpukick=%d: a native record goes to the GPU in pieces while it is written (%s, at most %lu pieces)%s", s_kick,
               s_kick_fixed ? "pieces of fixed size" : "first piece, then each as large as twice what went out",
               (unsigned long)s_kick_max, s_kick == 6 || s_kick == 7 ? " [debug: the render thread is not woken]" : "");
    }
    s_vr.direct = s_direct != 0;
    s_vg.direct = 1;
    vunif_reset_u(&s_vg);
    s_rec[s_cur].st_on = stereo_master();
    if (s_onehop) {
        oh_record_start(); /* the first record */
    }
    {
        int n = plat_switch_int("gpuhangloc", 0); /* Debug mode only (the switch lookup is filtered in retail mode) */
        s_hl_n = n > 0 ? (u32)n : 0;
        int pn = plat_switch_int("gpuprof", 0); /* Debug mode only */
        if (pn > 0 && n <= 0) {
            s_hl_n = (u32)pn;
        }
        if (pn > 0) {
            s_gp_on = 1;
            Thread gt = s_gp_thread = threadCreate(gp_sampler, NULL, 16 * 1024, 0x1F, -2, false);
            PLOG_W("gpuprof=%d: GPU time per chunk of %lu draws, a line set every 60 frames%s", pn, (unsigned long)s_hl_n,
                   gt != NULL ? "" : " (sampler thread failed: no times)");
        }
        if (s_hl_n) {
            PLOG_W("gpuhangloc=%lu: command lists are cut into chunks of %lu draws (one GX entry each, up to 20 per record)",
                   (unsigned long)s_hl_n, (unsigned long)s_hl_n);
        }
    }
    s_hang_recover = plat_switch_int("gpuhangrecover", 0) != 0; /* with gpuhangtest=N: the pretend hang ends at a GPU reset */
    s_hang_times = plat_switch_int("gpuhangtimes", 1);          /* how many records pretend to hang */
    stall_init();
    LightEvent_Init(&s_fence_ev, RESET_STICKY);
    PLOG_I("gpu: gpusyncall %d gpufence %d gxflushrender %d gxstatedelta %d gxurow %d gxsync %d", s_sync_all,
           s_gpu_fence, s_flush_on_render, s_state_delta, s_urow, !s_threaded);
    /* The render thread runs on core 2 on the New 3DS, on core 1 on the old one (console 2026-12-03: core 1 costs +5 ms). */
    const int core = plat_is_new3ds() ? 2 : 1;
    if (s_threaded) {
        s_thread = threadCreate(render_thread, NULL, 64 * 1024, 0x2E, core, false);
        if (s_thread == NULL) {
            PLOG_W("gpu: no render thread on core %d, rendering on the game thread", core);
            s_threaded = 0;
        }
    }
    PLOG_I("gpu: EFB %dx%d (rotated), render thread %s %d, rot %d, draw merge %d", TARGET_W, TARGET_H,
           s_threaded ? "on core" : "off", core, s_rot, s_merge);
    static const char* const k_res_names[] = {"GC Native", "GC Wide", "3DS Native", "3DS Wide", "Performance"};
    PLOG_I("gpu: resmode=%d (%s): game EFB 608x480 rendered at %dx%d, %d EFB columns added on each side", s_resmode,
           k_res_names[s_resmode], (int)((608 + 2 * s_wide_pad) * s_nk_x), (int)(480 * s_nk_y), (int)s_wide_pad);
    if (plat_switch_has("gputest")) {
        gpu_selftest();
    }
}

int plat_gpu_resmode(void) { return s_resmode; }
float plat_gpu_wide_pad(void) { return s_wide_pad; }

/* Debug mode (plat_linstat_log): what the record vertex arenas (2 x ARENA_VERTICES) held, since the last call. */
void plat_gpu_arena_log(void) {
    if (s_ar_peak == 0 && s_ar_flush == 0) {
        return; /* the arenas were not used since the last line: nothing to say */
    }
    PLOG_I("gpuarena: record vertex peak %lu of %lu (%lu KB of %lu KB), largest draw %lu, frame total peak %lu, segment flushes %lu",
           (unsigned long)s_ar_peak, (unsigned long)ARENA_VERTICES, (unsigned long)(s_ar_peak * sizeof(PlatGpuVertex) >> 10),
           (unsigned long)(ARENA_VERTICES * sizeof(PlatGpuVertex) >> 10), (unsigned long)s_ar_maxdraw,
           (unsigned long)s_ar_framepk, (unsigned long)s_ar_flush);
    s_ar_peak = s_ar_maxdraw = s_ar_framepk = s_ar_flush = 0;
}
