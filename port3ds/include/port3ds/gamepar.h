/* Game-side counters, the name index and the parallel map draw pass (docs/PORT_3DS_GAMEPAR.md).
 *
 * Step 0, switch gamecnt=N (port3ds/game/gamecnt.c): per-frame counts of the game's hot loops, logged as
 * [GAMECNT] lines every N game frames: map objects mapDisp walks and the dispEntry calls it makes, the name
 * lookups (mapGetMapObj, hitNameToPtr, lightNameToPtr) with their probe lengths and top callers, qqsort calls
 * by caller with their element counts, hitCheckVecFilter and animPoseMain calls. jobprobe=1 adds the round
 * trip of an empty job to each worker.
 *
 * Step 1, switch mapnameidx=1 (port3ds/game/nameidx.c): the three name lookups use a hash index instead of a
 * linear strcmp walk. The index keeps the items in walk order (entry, then joint), so it returns the first
 * match, as the walk does; the DELETED (hit) and ENABLED (light) flags are tested at lookup time on the
 * same-name candidates in that order. mapnameidx=2 also runs the walk and counts the lookups whose results
 * differ ([NAMEIDX] lines).
 *
 * Step 3, switch mapdispjob=1 (src/driver/mapdrv.c, TARGET_PORT): mapDisp computes the matrices first, then
 * each object's outcome (skip stage, depth, mode, dispEntry calls) in parallel (plat_job_pfor_dyn), then
 * applies the outcomes in object order. mapdispjob=2 also runs the original loop and compares its dispEntry
 * records and screen rectangles with the parallel pass ([MAPDISPJOB] lines).
 *
 * Step 5, switch mapmtxjob=1 (src/driver/mapdrv.c, TARGET_PORT): mapReCalcMatrix computes the roots' own matrices,
 * then the child chain of each root in segments of mapmtxseg (default 8) siblings, with their subtrees, in
 * parallel (plat_job_pfor_dyn). mapmtxjob=2 also runs the serial walk from the same state and compares every
 * modelWorldMtx and the flags ([MAPMTXJOB] lines).
 *
 * Every switch is off by default. None of this exists in the GameCube build. */
#ifndef PORT3DS_GAMEPAR_H
#define PORT3DS_GAMEPAR_H

#include <dolphin/types.h>

struct MapObject;
struct MapWork;
struct HitEntry;
struct LightEntry;
struct LightWork;

/* ---- Step 0: counters ---- */
extern int port_gamecnt; /* -1 unread, 0 off, else the log interval in frames */
int port_gamecnt_probe(void);
static inline int port_gamecnt_on(void) { return port_gamecnt > 0 || (port_gamecnt < 0 && port_gamecnt_probe() > 0); }
void port_cnt_qqsort(void* caller, u32 n);

/* switch dispgroup (port3ds/game/dispgroup.c): the dispSort hook and per-file "is this an opaque-band draw callback" tests */
void port_disp_group(void);
/* switch dispfast (gx_state.c gx_disp_same, dispgroup.c port_dispfast_mode): dispDraw skips its seven pixel-state
 * setters when they would all be no-ops. prof: 0 mode 0, 1 mode 3, 2 mode 1, 3 mode 4, 4 modes 2/5/9/10.
 * gx_disp_same returns 1 only when a mode word is clear and every word already holds the values. */
int gx_disp_same(int prof, int alpha_update, float zscale);
void gx_disp_stamp(unsigned int out[2]);
void port_dispfast_note(int hit, const unsigned int* before, const unsigned int* after);
int port_dispfast_mode(void); /* 0 off, 1 skip, 2 verify (never skips, checks); Debug mode only, read once */
int port_dispcls_map(const void* cb);
int port_dispcls_npc(const void* cb);
int port_dispcls_mario(const void* cb);
int port_dispcls_party(const void* cb);
int port_dispcls_mobj(const void* cb);
void port_cnt_hitvec(void);
void port_cnt_animpose(void);
void port_cnt_mapdisp(u32 objects, u32 entries, u64 ticks);
void port_cnt_lookup_ticks(u64 ticks); /* nameidx.c: time in the three lookups */
/* Once per game frame (vi.c frame hooks). */
void port_gamepar_frame(u32 frame);
/* The name-lookup counters (nameidx.c reports each lookup here when gamecnt is on). kind: 0 map, 1 hit, 2 light. */
void port_cnt_lookup(int kind, void* caller, u32 probes, u32 compares);

/* ---- Step 1: name index ---- */
/* -1 unread; 0: the game's own walk; else the lookups go through port3ds/game/nameidx.c (mapnameidx, or gamecnt
 * for the probe counts of the walk). */
extern int port_nameidx_route;
int port_nameidx_probe(void);
static inline int port_nameidx_on(void) { return port_nameidx_route > 0 || (port_nameidx_route < 0 && port_nameidx_probe() > 0); }
struct MapObject* portMapGetMapObj(struct MapWork* wp, const char* name, void* caller);
struct HitEntry* portHitNameToPtr(struct MapWork* wp, const char* name, void* caller);
struct LightEntry* portLightNameToPtr(struct LightWork* wp, const char* name, void* caller);
/* The map objects, hit entries or lights may have changed (loads, unloads, mobj hit entries, light entries):
 * the indexes are rebuilt at their next lookup. */
void portNameIdxChanged(void);
extern u32 port_mapdc_epoch; /* counts portNameIdxChanged calls (switch mapdc, src/driver/mapdrv.c) */
void portMapDcFrame(u32 frame); /* [MAPDC] totals every 120 frames */
void portNpcDcFrame(u32 frame); /* [NPCDC] totals every 120 frames (switch npcdc, src/driver/npcdrv.c) */
void portHitDcFrame(u32 frame); /* [HITDC] totals every 120 frames (switch hitdc, src/driver/hitdrv.c) */
void portNpcPoseDcFrame(u32 frame); /* [NPCPOSEDC] totals every 120 frames (switch npcposedc, src/driver/npcdrv.c) */
void port_nameidx_frame(u32 frame);

/* ---- Step 3: mapDisp in phases (src/driver/mapdrv.c) ---- */
void portMapDispJobFrame(u32 frame); /* [MAPDISPJOB] totals every 120 frames */
void portSortJobFrame(u32 frame);    /* [SORTJOB] totals every 120 frames (src/system.c, step 4) */

/* ---- Step 5: mapReCalcMatrix subtrees in parallel (src/driver/mapdrv.c) ---- */
void portMapMtxJobFrame(u32 frame); /* [MAPMTXJOB] totals every 120 frames */

/* ---- Step 6: early pose evaluation (src/driver/animdrv.c) ----
 * Switch animprejob=1: at the start of a window, the poses the previous window evaluated (animPoseMain, no paper
 * overlay, not a shared paper pose, float scratch off) are evaluated in place on job worker 0, each with a backup of
 * what it writes. The game's animPoseMain call reuses the result when its key (file, animation, time, pose clock and
 * flags, rotation, camera, buffers) is unchanged; any other driver access to the pose, and the window's end, restore
 * the backup first. animprejob=2: each reuse restores the backup, runs the call and compares scalars and buffers
 * ([ANIMPREJOB] lines). animprewin=0: the window is camDraw (field characters); 1: from marioStMain to the end of
 * camDraw (battle units are evaluated in btlDispMain, in the game logic). */
void portAnimPreBegin(int where); /* 0 camDraw start, 1 marioStMain start */
void portAnimPreEnd(void);        /* camDraw end */
void portAnimPreFrame(u32 frame); /* [ANIMPREJOB] totals every 120 frames */

/* ---- Game-time census (Debug mode only; gxthreadstats=N): per-subsystem timers on the game thread ----
 * port3ds/game/gametime.c. marioStMain marks the time since the previous mark to the subsystem it just ran
 * (PORT_GT); camDraw (marioStDisp) is one more slot. Every N frames (gxthreadstats) a [GAMETIME] block: ms per frame
 * per subsystem, their sum, the frame's busy time (frame start to the frame hooks, minus the retrace wait) and
 * "other" = busy - sum. Off: one load and branch per mark. No effect on game state. */
enum {
    GT_PRE, GT_SEQ, GT_CARD, GT_BG, GT_SHADOW, GT_ANIM, GT_BATTLE, GT_CAM, GT_WINDOW, GT_MAP, GT_HIT, GT_EVT, GT_MAPDISP,
    GT_MARIO, GT_MOBJ, GT_NPC, GT_FADE, GT_IMG, GT_LIGHT, GT_OFFSCREEN, GT_ITEM, GT_CASE, GT_ICON, GT_EXT, GT_PSND,
    GT_WIN, GT_STATUSWIN, GT_ENV, GT_COUNTDOWN, GT_NAMEENT, GT_WINMGR, GT_EFF, GT_TAIL, GT_CAMDRAW, GT_NSLOT
};
/* second level: totals of callees, inside the slots above (camDraw, marioMain, evtmgrMain) */
enum { GT2_EVTCMD, GT2_CAMLETTER, GT2_DISPSORT, GT2_DISPDRAW, GT2_SYSDUMMY, GT2_ANIMPREEND, GT2_DISPREINIT, GT2_M_MARIOUSEPARTY, GT2_M_MARIOMOTION, GT2_M_MARIOMOVE, GT2_M_MARIOCHKOVERHEAD, GT2_M_MARIOCHKGND, GT2_M_MARIOCHKGND2, GT2_M_MARIOCHKTOGE, GT2_M_MARIOPREDISP, GT2_M_MARIOBALLOONMAIN, GT2_M_MARIOBOTTOMLESS, GT2_M_MARIOFORCEMOVEMAIN, GT2_M_PARTYMAIN, GT2_M_MARIOCAMMAIN, GT2_M_MARIOMAINEND,
       /* third level (Debug mode only): Mario and partner collision (inclusive times; they nest) */
       GT2_M_MOVEMAIN, GT2_M_SCREENPOS, GT2_M_CHKWALL, GT2_M_SEARCHFRONTWALL, GT2_M_WALLAROUND, GT2_M_DOU10, GT2_M_STAYWALL, GT2_M_SEARCHUNDER, GT2_M_SEARCHGROUND, GT2_M_CHKFRONTSTEP, GT2_M_CHKRUB,
       GT2_P_USEPARTY, GT2_P_DRIVE, GT2_P_MOVEFUNC, GT2_P_WAIT, GT2_P_KEMURI, GT2_P_SCREENPOS, GT2_P_PREDISP, GT2_P_CHKWALL, GT2_P_CHKGND, GT2_P_SEARCHGND, GT2_P_FRONTSTEP, GT2_P_WALLFRONT, GT2_P_FRONTWALL, GT2_P_HEAD, GT2_P_WALLAROUND, GT2_P_BETWEEN,
       /* mobjMain's callees (Debug mode only): animPoseMain of each object, each object's mainFunc */
       GT2_MOBJ_POSE, GT2_MOBJ_FUNC,
       /* animPoseMain (every caller, Debug mode only): the keyframe advance, the output arrays (blend / copy) */
       GT2_ANIM_ADV, GT2_ANIM_OUT,
       /* evtmgrMain: the run-order build (Debug mode only) */
       GT2_EVT_PRI,
       GT2_NONE, GT2_NSLOT };
/* ---- Core-0 profiler (Debug mode only; switch gameprof=N, port3ds/game/gameprof.c) ----
 * Hierarchical scopes on the game thread with EXCLUSIVE time (a scope's children are taken off), calls per frame and
 * two ARM11 events per scope (gameprofev=a,b; default drmiss,imiss), logged as [GAMEPROF] lines every N frames. Scopes:
 * the marioStMain slots and camDraw (GT_*), the two frame-end calls of main.c (GP_BEFORE, GP_DONE), the GT2 sites
 * (GP_L2 + GT2_*), one scope per dispDraw callback function (GP_CB, keyed by address; tools/port3ds/gameprof_names.py
 * maps the addresses to names), the GX fence waits (GP_FENCE + why, charged from gx_frame_fence_add), and GP_ROOT: what
 * runs outside every scope. Off: one load and branch per site (port_gp_on is 0 in a retail build: never probed).
 * port_gp_on: -1 unread (marioStMain's GTBEGIN reads the switch), 0 off, 1 on. */
#define GP_NFENCE 8
#define GP_NCB 64
#include "port3ds/gpsub.h"
enum { GP_BEFORE = GT_NSLOT, GP_DONE, GP_ROOT, GP_CAL,
       GP_L2, GP_FENCE = GP_L2 + GT2_NSLOT, GP_CB = GP_FENCE + GP_NFENCE, GP_CBOVF = GP_CB + GP_NCB,
       GP_SUB, /* + GPS_*: the sub-scope rows inside the callbacks (gpsub.h) */
       GP_N = GP_SUB + GPS_NSLOT };
extern int port_gp_on;
int port_gp_probe(void);
/* cls: 1 level-1 (always taken), 2 dispDraw callback, 3 GT2 site, 4 sub-scope (2, 3 and 4 are capped per frame: gameprofmax).
 * Returns 1 when a scope was opened (then port_gp_end closes it), 0 when dropped or another thread. */
int port_gp_begin(int id, int cls);
int port_gp_cb_begin(const void* callback);
void port_gp_end(void);
void port_gp_wait(int why, u64 ticks); /* a fence wait that just ended (gx_frame_fence_add): moved out of the scope it ran in */
void port_gp_frame(void);              /* once per game frame (vi.c frame hooks) */
static inline void port_gp_poll(void) {
    if (port_gp_on < 0) {
        port_gp_probe();
    }
}
/* A scope around one call (main.c's frame-end calls). */
#define GP_CALL(id, call)                                       \
    do {                                                        \
        int gp_c = port_gp_on > 0 ? port_gp_begin((id), 1) : 0; \
        call;                                                   \
        if (gp_c)                                               \
            port_gp_end();                                      \
    } while (0)
extern const char* const port_gt_name[GT_NSLOT];
extern const char* const port_gt_name2[GT2_NSLOT];

/* ---- Ablation (Debug mode only; port3ds/game/ablate.c) ----
 * Switch ablate=a,b,c: the named blocks are not run (measurement runs only: game state and picture change).
 * Names: a marioStMain slot (the names of gametime.c: npc, mario, evtmgr, ...), a second-level name (partyMain,
 * marioMove, dispDraw, ...), cb:<hex> (a dispDraw callback by address), cball (every dispDraw callback; the
 * per-entry GX state set-up stays), gxwords (the GX words side returns early at every draw boundary: PICA state build,
 * uniform rows, conversion, frame-list emission; the GX state machine, display-list batches and the route bookkeeping
 * run), poseeval (animPoseMain returns at once inside the camDraw window). docs/PORT_3DS_CORESPLIT.md, S1.
 * Off: one load and branch per site. */
extern int port_abl_gxw;
extern int port_abl_nmapw; /* ablate=nmapw|nmapwc (S9 bound for prebuilt words per nmap part) */
extern int port_abl_pose;
extern int port_abl_shvol; /* ablate=shvol (1) / shvols (2): S11 bound of the cylinder-shadow volume passes */
/* ablate=cb_shadow|cb_npc|cb_map|cb_mario|cb_party|cb_mobj|cb_win|cb_icon: the named dispDraw callback returns at once
 * (same as cb:<hex>, but by name, so the key is the same in every build; docs/PORT_3DS_60FPS_PATH.md, ablation check of the census) */
enum { ABLCB_SHADOW = 1, ABLCB_NPC = 2, ABLCB_MAP = 4, ABLCB_MARIO = 8, ABLCB_PARTY = 16, ABLCB_MOBJ = 32, ABLCB_WIN = 64, ABLCB_ICON = 128 };
extern unsigned port_abl_cbm;
/* ablate=npc_pose|npc_mtx|npc_rmtx|npc_mat|npc_nat|npc_disp: inside npcDisp (field NPC draw callback) only: animPoseMain left out
 * (npc_pose), mtx_setup left out and the last matrix reused (npc_mtx), the renderProc matrix block (npc_rmtx), the material
 * block (npc_mat), vertex emission (npc_nat), the whole dispProc walk with everything before it kept (npc_disp). The pc_ bits
 * are set only while npcDisp runs. docs/PORT_3DS_60FPS_PATH.md, "NPC core-0 split". */
enum { NPCA_POSE = 1, NPCA_MTX = 2 };
extern unsigned port_abl_npc;  /* NPCA_ bits */
extern int port_abl_npc_pc;    /* PCA_ bits applied during npcDisp */
extern int port_abl_nmapgx; /* ablate=nmapfmt|nmapdyn|nmapgx: nmap fallback parts (format 1, dyn 2) are not drawn */
#include "port3ds/posecost.h"
extern int port_abl_on; /* -1 unread, 0 off, 1 on */
int port_abl_probe(void);
int port_abl_test(int kind, int id); /* kind 0: GT slot, 1: GT2 id */
int port_abl_cb_skip(const void* callback);
static inline int port_abl_skip1(int slot) { return port_abl_on != 0 && port_abl_test(0, slot); }
static inline int port_abl_skip2(int id) { return port_abl_on != 0 && port_abl_test(1, id); }
u64 port_gt_t0(void);
extern int port_gt_cur;
extern int port_gt_top; /* the outermost (GT2 call) slot running */ /* the innermost second/third-level slot running: collision calls are charged to it */
/* A second-level timer around a call (Debug mode, census on; gametime2=1 adds the per-event-command one). */
#define GT2(id, call)                                                    \
    do {                                                                 \
        int gt2_prev = port_gt_cur, gt2_ptop = port_gt_top;              \
        int gt2_gp = port_gp_on > 0 ? port_gp_begin(GP_L2 + (id), 3) : 0; \
        u64 gt2_t0 = port_gt_on > 0 ? port_gt_t0() : 0;                  \
        if (port_gt_on > 0)                                              \
            { port_gt_cur = (id); if (gt2_ptop == GT2_NONE) port_gt_top = (id); } \
        if (!port_abl_skip2(id))                                         \
            { call; }                                                    \
        if (port_gt_on > 0) {                                            \
            port_gt_add2(id, gt2_t0);                                    \
            port_gt_cur = gt2_prev;                                      \
            port_gt_top = gt2_ptop;                                      \
        }                                                                \
        if (gt2_gp)                                                      \
            port_gp_end();                                               \
    } while (0)
/* A scope timer: one line at the top of a function; the cleanup runs at every return. */
typedef struct PortGtScope { u64 t0; int id, prev, gp; } PortGtScope;
PortGtScope port_gt_scope_begin(int id);
void port_gt_scope_end(PortGtScope* s);
#define GT2_SCOPE(id) PortGtScope gt2_scope_ __attribute__((cleanup(port_gt_scope_end))) = port_gt_scope_begin(id)

/* Collision census: ray casts (hitCheckVecFilter), sphere checks, per slot. */
typedef struct PortGtHv { u32 vis, fil, sph, tri, tested, hit; } PortGtHv; /* active entries visited, passed the filter, passed the sphere test, triangles in range, triangles run through the ray test, triangles hit */
extern PortGtHv port_gt_acc;
void port_gt_hv_end(int cls, u64 t0, u64 qhash, int hit, void* caller); /* cls 0 xz, 1 down, 2 up, 3 any; qhash = hash of the query (pos, dir, dist, callback) */
void port_gt_sphere(u32 vis, u32 tri, u64 t0, void* caller);
void port_gt_objxz(u32 tri, void* caller);
extern int port_gt_on;  /* -1 unread, 0 off, 1 on */
extern int port_gt_sub; /* second level on (switch gametime2=1, with gxthreadstats): adds a tick pair per evtmgrCmd */
int port_gt_probe(void);
void port_gt_begin(void);   /* start of marioStMain: the clock starts, nothing is charged */
void port_gt_mark(int slot); /* charge the time since the last mark to slot */
void port_gt_cb(const void* callback, u64 t0, u32 cam, u32 mode); /* dispDraw callback, by address (S7) */
void port_gt_add2(int id, u64 t0); /* second level: charge the time since t0 */
void port_gt_frame(u64 busy_ticks); /* frame hooks, once per game frame */
static inline int port_gt_active(void) { return port_gt_on > 0 || (port_gt_on < 0 && port_gt_probe() > 0); }

#endif
