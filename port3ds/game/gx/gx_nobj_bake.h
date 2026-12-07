/* Retained-object mesh bake (gx_nobj_bake.c); platform-free, shared with the host test. */
#ifndef GX_NOBJ_BAKE_H
#define GX_NOBJ_BAKE_H

#include <stdint.h>

#include "port3ds/nobj.h"

#ifdef __cplusplus
extern "C" {
#endif

/* GX primitive codes (GXPrimitive values). */
enum {
    NOBJ_PRIM_QUADS = 0x80,
    NOBJ_PRIM_TRIANGLES = 0x90,
    NOBJ_PRIM_TRIANGLESTRIP = 0x98,
    NOBJ_PRIM_TRIANGLEFAN = 0xA0,
};

#define NOBJ_MAX_SLOTS 6u         /* pos, nrm, clr0, 3 texcoords (the shader path takes at most 3) */
#define NOBJ_MAX_PRIM_VERTS 4096u /* gx_pipe.c's limit for one primitive */
#define NOBJ_MAX_BAKE_VERTS 4096u /* unique vertices: the immediate ring's limit for one draw */
#define NOBJ_MAX_SENT 32768u      /* vertices the source primitives send */
#define NOBJ_MAX_IDX 49152u       /* triangle indices (the record's index arena holds 192 K) */

/* nanimref: the lowest and highest index value one tuple slot takes over the mesh's vertices, whole (u16 arrays) and low
 * byte (u8 arrays); the array span a draw reads is computed from them without a pass over the tuples. */
typedef struct NobjRange {
    uint16_t lo16, hi16, lo8, hi8;
} NobjRange;

struct NobjMesh {
    uint8_t prim; /* of the source primitives */
    uint32_t slots;
    uint32_t nverts;    /* unique vertices */
    uint32_t nidx;      /* triangle indices */
    uint32_t src_verts; /* vertices the source primitives send */
    uint16_t* tuples;   /* nverts x slots index values */
    uint16_t* idx;      /* nidx, into tuples' vertices */
    NobjRange rng[NOBJ_MAX_SLOTS]; /* per slot, set at bake (nanimref) */
};

/* nanimref: nobj_free_mesh calls it before it frees (the client fences the words side: events may still read the mesh) */
extern void (*nobj_free_hook)(void);

/* nobj_bake_mesh and nobj_free_mesh: port3ds/nobj.h */
/* The immediate path's triangle list of the same primitives, numbering their vertices 0..sum(counts)-1 in send
 * order (the reference a verify decodes against). Returns the index count. */
uint32_t nobj_ref_tris(uint8_t prim, const uint16_t* counts, uint32_t nprims, uint16_t* ix);

#ifdef __cplusplus
}
#endif

#endif
