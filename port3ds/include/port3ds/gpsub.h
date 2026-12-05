/* gameprof sub-scopes (Debug mode only, switch gameprof=N; port3ds/game/gameprof.c).
 *
 * Finer rows INSIDE the dispDraw callbacks: one "region" is one animation node (dispProc + renderProc), one map object
 * (_mapDispMapObj) or one shadowDisp call. A region is opened with port_gp_sub_begin(kind); inside it, GPL(id) marks the
 * END of a segment: the time since the previous mark (or the begin) goes to the row `id` (EXCLUSIVE; the callback's row
 * gets the rest). One counter read per mark (~1 us, "one read" in the gameprof header; the read cost is taken off). The
 * region is closed with port_gp_sub_end().
 *
 * Sampling: switch gameprofsub=N (default 0: no regions; N>=1 turns them on): only every Nth anim node / map object is a region (picked at random,
 * deterministic LCG), the sub rows are scaled by N when logged and the callback rows get the unsampled share back, so
 * rows stay comparable. Shadow regions are always taken (few per frame).
 *
 * Off (Debug mode off, gameprof=0, retail): port_gp_sub is 0, every site is one load and a branch. No effect on the game. */
#ifndef PORT3DS_GPSUB_H
#define PORT3DS_GPSUB_H

/* ids 0..GPS_MCN-1 are the mapcost buckets (port3ds/mapcost.h MC_*: a map region's laps are the existing MC_LAP points) */
enum {
    GPS_MCN = 40,
    GPS_M_CULL = 33,   /* map: nmapCullCount + nmapObjOutside (the view volume test) */
    GPS_M_TEXMTX = 34, /* map: mapSetTextureMatrix per part (MC_PSETUP is then the blend setter only) */
    GPS_A_NODE = GPS_MCN, /* anim: pushGXModelMtx_* (the node's matrix) */
    GPS_A_DISPCB,         /* anim: world positions / matrices, the pose's dispCallback */
    GPS_A_MTX,            /* anim: PSMTXConcat(view, model) and PSMTXInvXpose */
    GPS_A_LOAD,           /* anim: GXLoadPosMtxImm, GXLoadNrmMtxImm, GXSetCurrentMtx */
    GPS_A_SETUP,          /* anim: shape fetch, cull mode, vertex array pointers */
    GPS_A_LIGHT,          /* anim: per draw: MTXMultVec + mapSetMaterialLight */
    GPS_A_TEX,            /* anim: per draw: animSetMaterial_Texture */
    GPS_A_BLEND,          /* anim: per draw: mapSetMaterialLastStageBlend, fog */
    GPS_A_TEV,            /* anim: per draw: mapSetMaterialTev */
    GPS_A_PAPER,          /* anim: per draw: paper texture changes, overlay */
    GPS_A_LAYOUT,         /* anim: per draw: vertex layout (gx_memo + the GXSet* calls) */
    GPS_A_DRAW,           /* anim: per draw: nanimDraw or the GXBegin loops */
    GPS_S_POLY,           /* shadow: shadowCharShadowDisp_Polygon */
    GPS_S_SETUP,          /* shadow: the setters between the draws */
    GPS_S_CYL,            /* shadow: cylinderShadowDraw */
    GPS_S_TEX,            /* shadow: shadowCharShadowDisp_Texture */
    GPS_S_COLL,           /* shadow: shadowCharShadowDisp_Collision (placement rays) */
    GPS_S_PROJ,           /* shadow: shadowCharShadowDisp_Projection */
    GPS_S_BEGIN,          /* shadow: shadowBegin (render target switch, matrices) */
    GPS_S_END,            /* shadow: projShadowEnd / depthShadowEnd */
    GPS_X_STATEEV,        /* gx: state_event_i (a scope: the GX state words sent to the ring), inside any region */
    GPS_NSLOT
};

extern int port_gp_sub; /* 0 no region open, 1 anim, 2 map, 3 shadow (the region kind) */
extern int port_gp_rl;  /* inside gx_dlcache_run_lists of a map region: MCRL laps run */

int port_gp_sub_begin(int kind); /* 1: a region is open (then port_gp_sub_end closes it), 0: not sampled or over budget */
void port_gp_sub_end(void);
void port_gp_sub_lap(int id);
int port_gp_sub_open(int id); /* a real nested scope (state_event); close with port_gp_end() */
void port_gp_end(void);

#define GPL(id)                    \
    do {                           \
        if (port_gp_sub)           \
            port_gp_sub_lap((id)); \
    } while (0)

#endif
