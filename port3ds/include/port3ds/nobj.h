/* Retained objects: the game-agnostic native-renderer API on the port side (docs/archive/PORT_3DS_NATIVE_RENDER.md).
 *
 * A client (src/driver/animdrv.c under TARGET_PORT, switch nanim) bakes the static topology of a set of GX
 * primitives once (nobj_bake_mesh: unique vertex tuples, one u16 triangle list) and then, per frame, sets the GX
 * state and vertex arrays as before and draws the mesh with one call in place of its GXBegin loops (nobj_draw). The
 * GX state the game set is used as it is (gxone's interned classes, the vertex shader's uniform and light blocks),
 * so the draw differs from the GX path only in its vertex and index addresses and counts.
 *
 * Needs gximmfl (so gxchunk, gxone, gxthread=0). nobj_draw returns 0 when the draw must go through GX: the caller
 * runs its GX loops (the fallback), and the reason is counted. Implementation: port3ds/game/gx/gx_nobj.c (the
 * draw, the verify, the counters) and gx_nobj_bake.c (the bake, platform-free; tools/port3ds/nanim_test). */
#ifndef PORT3DS_NOBJ_H
#define PORT3DS_NOBJ_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NobjMesh NobjMesh;

/* nprims primitives of type `prim` (a GXPrimitive: quads, triangles, strip or fan), counts[p] vertices each, their
 * vertices' index writes in send order (`slots` u16 per vertex, the GXPosition1x16 / GXNormal1x16 / ... values in
 * the vertex description's order) in `tuples`. NULL (with *why, NOBJ_W_*) when the set cannot be baked. */
NobjMesh* nobj_bake_mesh(uint8_t prim, const uint16_t* tuples, uint32_t slots, const uint16_t* counts, uint32_t nprims,
                         uint32_t* why);
void nobj_free_mesh(NobjMesh* m);

/* 1 when the native path can run at all (gximmfl on); a client checks it once and stays on GX otherwise. */
int nobj_available(void);
/* Draws mesh m with the current GX state and arrays, vertex format `vtxfmt`. `ident` names the draw for the
 * route (the same pointer every frame). 1: drawn (or nothing to draw); 0: the caller draws it through GX. */
int nobj_draw(const NobjMesh* m, uint8_t vtxfmt, const void* ident);
/* nobj_draw with flags. NOBJ_DF_SCRATCH: the game's vertex arrays are a scratch it rewrites between draws (the float
 * scratch), so a draw event must carry copies (nanimref keeps these on the copy path). */
#define NOBJ_DF_SCRATCH 1u
int nobj_draw_ex(const NobjMesh* m, uint8_t vtxfmt, const void* ident, unsigned flags);
/* Verify (a client's mode 2): m's triangles and the GX path's triangles of the same primitives (`tuples`, `counts`
 * as given to the bake, built from the game's data now), both converted from the current arrays through the
 * immediate path's conversion, compared vertex by vertex in triangle order. Nothing is drawn (the caller then draws
 * through GX: the picture is the reference). Returns the number of differing triangle vertices (0: equal); a
 * different index count counts as one. */
uint32_t nobj_verify(const NobjMesh* m, uint8_t vtxfmt, const uint16_t* tuples, const uint16_t* counts,
                     uint32_t nprims);

/* Fallback reasons a client counts (the nobj line of gxthreadstats). */
enum {
    NOBJ_F_PAPER,     /* a paper or paper-turn pose */
    NOBJ_F_GXFUNC,    /* a pose with a GX callback (animPoseSetGXFunc) */
    NOBJ_F_DRAWSHAPE, /* animPoseDrawShape */
    NOBJ_F_OFFSCREEN, /* not the main 3D camera */
    NOBJ_F_BAKE,      /* not baked (too large, no memory) */
    NOBJ_F_PIPE,      /* no gximmfl now, a display list recording or caching, the record ring */
    NOBJ_F_OLD,       /* the front end's old path: bounding box armed, dump, matrix indices */
    NOBJ_F_CPU,       /* routed to the CPU (state not shader-eligible, or the group's path this frame) */
    NOBJ_F_VERIFY,    /* verify mode: drawn through GX after the compare */
    NOBJ_F_COUNT
};
void nobj_note_fallback(int reason);
/* Why a paper fallback (NOBJ_F_PAPER) was taken: a mask of NOBJ_P_*; counted per mask in the nobj line (paperwhy). */
enum { NOBJ_P_TYPE = 1, NOBJ_P_PERA = 2, NOBJ_P_OVERLAY = 4, NOBJ_P_DATA = 8, NOBJ_P_MASKS = 16 };
void nobj_note_paper(unsigned mask);

/* vchg (Debug mode only, with gxthreadstats=N; docs/archive/PORT_3DS_PICA_RENDER_DESIGN.md stage 0 and 9): how many native draws
 * had pose arrays whose bytes changed since the pose's last draw. The client calls NOBJ_VCHG before nobj_draw with the
 * pose (the key) and its position and normal arrays; the table hashes each pose's arrays once a frame. First sight of
 * a pose, or a gap of more than one frame, counts as changed. Counted in the nobj line (`vchg`). Off: one load and one
 * branch (port_nobj_vchg is -1 until nobj_available has run, 0 with Debug mode or gxthreadstats off). */
extern int port_nobj_vchg;
void nobj_note_vchg(const void* key, const void* a, uint32_t abytes, const void* b, uint32_t bbytes);
#define NOBJ_VCHG(key, a, abytes, b, bbytes) \
    do { if (port_nobj_vchg > 0) nobj_note_vchg((key), (a), (abytes), (b), (bbytes)); } while (0)

/* why a mesh was not baked */
enum { NOBJ_W_SHAPE = 1, NOBJ_W_SIZE = 2, NOBJ_W_MEM = 3 };

#ifdef __cplusplus
}
#endif

#endif
