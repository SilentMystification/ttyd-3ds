/* Map draw cost timers (Debug mode only, switch mapcost=1; the line comes with gxthreadstats=N). Lap timing: inside a map draw
 * callback (mapDispMapObj, mapDispMapGrp and their _off variants, src/driver/mapdrv.c) every mc_lap(bucket) charges
 * the time since the previous lap (or the callback's start) to `bucket`, with the setters, list calls and GX-level draws
 * seen since then (setters and list calls only when gxown=N is also on: they come from its hooks). One tick read per lap,
 * the buckets partition the callback's time exactly. Off (the default, and Debug mode off): one load and branch per lap.
 * port3ds/game/gx/gx_ret.c has the counters and the log line. */
#ifndef PORT3DS_MAPCOST_H
#define PORT3DS_MAPCOST_H

#include <stdint.h>

#include "plat/plat.h"
#include "port3ds/gpsub.h" /* gameprof sub-scopes: the same laps also end a gameprof segment (port_gp_sub == 2) */

enum {
    MC_GLUE,     /* between the callback's start (or the last object) and the object's first line */
    MC_GROUPSET, /* in-group depth bias, blend mode and z mode setters */
    MC_MTX,      /* PSMTXConcat, GXLoadPosMtxImm (+ PSMTXInvXpose, GXLoadNrmMtxImm unless display-list), GXSetCurrentMtx */
    MC_CULLFOG,  /* cull mode get/set and mapSetObjFog */
    MC_LOOKUP,   /* nmapObj: the slot and the object's record (without a build) */
    MC_BUILD,    /* nmapBuildObj: the first draw's bake */
    MC_CTX,      /* gx_ret_ctx (native parts) */
    MC_PSETUP,   /* mapSetTextureMatrix, mapSetMaterialLastStageBlend (every part) */
    MC_LIGHTSEL, /* mapSetLight, nmapKey and its compare (lit parts) */
    MC_N_LIGHT,  /* native: mapSetMaterialL with the light objects only */
    MC_N_APPLY,  /* native: gx_ret_apply of the material and state deltas */
    MC_N_CLASS,  /* native: gx_ret_classes */
    MC_N_MESH,   /* native: gx_ret_draw_mesh: what is left after the MC_B_* laps inside it */
    MC_N_AFTER,  /* native: gx_ret_ctx_after, gx_ret_count */
    MC_GX_DL,    /* GX fallback, display-list part: mapSetPolygonVtxDesc, GXCallDisplayList, callPackedLists */
    MC_GX_LIT,   /* GX fallback, lit part: mapSetMaterial(L), mapSetPolygon */
    MC_REBAKE,   /* GX fallback after a key change: the bake again */
    MC_VERIFY,   /* nmap=2 verify path */
    MC_OLD,      /* the object has no nmap record: _mapDispMapObj's own part loops */
    MC_TAIL,     /* depth-bias projection, TEV callback reset, the callback's return */
    MC_SYNC,     /* _off callbacks: sysWaitDrawSync, bounding box */
    MC_B_PREV,   /* native mesh: gx_ret_draw_mesh's preamble, the list check, closing the previous batch, form_end */
    MC_B_CHK,    /* native mesh: bat_open's checks (epoch, trust, state compare, decisions) */
    MC_B_BEGIN,  /* native mesh: gx_draw_batch_begin (state build for the draw) */
    MC_BB_ENS,   /* native mesh, inside gx_draw_batch_begin: ensure_state (the class records to the PICA state) */
    MC_BB_VSH,   /* ... vsh_state */
    MC_BB_ROUTE, /* ... gx_vsh_batch_route */
    MC_B_CHUNK,  /* native mesh: the batch's close up to the chunk draw (plat_gpu_chunk_draw or the per-draw path) */
    MC_B_END,    /* native mesh: gx_draw_batch_end (counters, shader unit bookkeeping) */
    MC_B_REST,   /* native mesh: the rest of the close, the call's return */
    MC_BB_LIGHT, /* ... plat_gpu_vsh_light (lit parts) */
    MC_BB_CONST, /* ... plat_gpu_vsh_const (the uniform block's rows) */
    MC_DUMMY,    /* calibration */
    MC_N
};

enum { MCX_OBJ, MCX_CB, MCX_MTXLOAD, MCX_PARTS, MCX_N }; /* objects drawn, callbacks, matrix loads, parts */

extern int mc_on;
extern int mc_act; /* inside a callback with the timers on */
extern int mc_rl;  /* inside gx_dlcache_run_lists (a native mesh) in such a callback: the batch code's own laps run */
extern uint64_t mc_last;
extern uint64_t mc_tk[MC_N];
extern uint32_t mc_n[MC_N], mc_x[MCX_N];
extern uint32_t mc_pend_set, mc_pend_list; /* gxown hooks: setters and list calls since the last lap */
extern uint64_t mc_md_tk;                   /* mapDisp: ticks, calls, objects walked, dispEntry calls */
extern uint32_t mc_md_n, mc_md_walk, mc_md_q;
#ifdef TTYD_RETAIL
#define mc_on 0
#endif

void mc_init(void);
void mc_lap_slow(int bucket);
void mc_begin_slow(void); /* starts a callback: the counts since the last lap belong to other owners */
void mc_log(uint32_t frames);

static inline void mc_begin(void) {
    if (__builtin_expect(mc_on, 0) && !mc_act) {
        mc_begin_slow();
    }
}
static inline void mc_lap(int bucket) {
    if (__builtin_expect(mc_act, 0)) {
        mc_lap_slow(bucket);
    }
    if (__builtin_expect(port_gp_sub == 2, 0)) {
        port_gp_sub_lap(bucket);
    }
}
static inline void mc_lap_rl(int bucket) {
    if (__builtin_expect(mc_rl, 0)) {
        mc_lap_slow(bucket);
    }
    if (__builtin_expect(port_gp_rl, 0)) {
        port_gp_sub_lap(bucket);
    }
}
static inline void mc_end(void) {
    mc_act = 0; /* the return itself is not charged */
}

#endif
