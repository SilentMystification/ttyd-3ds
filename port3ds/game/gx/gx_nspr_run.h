/* Sprite runs (switch nspr, docs/PORT_3DS_NATIVE_RENDER.md, step 5): the platform-free part (host test:
 * tools/port3ds/nspr_test).
 *
 * A sprite is an immediate GX_QUADS primitive of 4 vertices (glyphs, icons, window pieces). Sprites that follow each
 * other with no other GX call between them (no setter, matrix or texture load, list, copy, fence, raw pipe command)
 * draw with the same state, so they are drawn as one primitive of 4 x N vertices: one route, one conversion, one draw
 * with 6 indices per sprite, in the same order. The vertices and the triangle list are the ones the separate draws
 * make (the geometry-equivalent identity rule): only the draw count and the index count differ.
 *
 * A run also ends when the next sprite has another vertex format, another caller (the route keys a record per caller),
 * another number of pipe writes, or the run is full. A sprite starts a run only when its writes are exactly 4 whole
 * vertices of its format (else it is drawn alone, as before), so every run is 4 x q whole vertices. */
#ifndef GX_NSPR_RUN_H
#define GX_NSPR_RUN_H

#include <stdint.h>

#define NSPR_MAX_QUADS 256u        /* sprites per run (1024 vertices: under the immediate path's 4096) */
#define NSPR_MAX_QUAD_SLOTS 128u   /* pipe writes per sprite (32 per vertex); a larger sprite is drawn alone */
#define NSPR_RUN_SLOTS (NSPR_MAX_QUADS * NSPR_MAX_QUAD_SLOTS / 4u) /* the run buffer, in pipe slots */

/* why a run ended (counted) */
enum {
    NSPR_E_STATE,  /* another GX call: state, matrix, texture, list, copy, fence, native draw */
    NSPR_E_PRIM,   /* a primitive that is not a sprite, or a sprite that cannot join any run (NSPR_X_*) */
    NSPR_E_FMT,    /* a sprite with another vertex format */
    NSPR_E_CALLER, /* a sprite from another caller */
    NSPR_E_SLOTS,  /* a sprite with another number of pipe writes (it starts the next run or is drawn alone) */
    NSPR_E_FULL,   /* NSPR_MAX_QUADS or the run buffer */
    NSPR_E_RAW,    /* raw pipe commands written between two sprites */
    NSPR_E_N
};

/* why a sprite could not join a run (drawn alone, as before; counted) */
enum {
    NSPR_X_REC,   /* the record ring (gxthread) or a translator */
    NSPR_X_DLREC, /* a display list being recorded or cached */
    NSPR_X_INDEX, /* an indexed attribute (the arrays are read at the draw) */
    NSPR_X_BIG,   /* more than NSPR_MAX_QUAD_SLOTS pipe writes */
    NSPR_X_SLOTS, /* its writes are not 4 whole vertices of its format (the GX path reads stale or extra slots) */
    NSPR_X_N
};

typedef struct {
    uint32_t q;     /* sprites in the run (0: none) */
    uint32_t w;     /* pipe writes per sprite */
    uint32_t slots; /* pipe slots used (q x w) */
    uint8_t fmt;
    const void* ra; /* the caller of the first sprite's GXBegin */
} NsprRun;

/* A sprite that would start a run: -1 when it may (w writes are 4 whole vertices of vs slots), else NSPR_X_SLOTS. */
static inline int nspr_run_starts(uint32_t w, uint32_t vs) { return w == 4u * vs ? -1 : NSPR_X_SLOTS; }

/* -1: a sprite (format fmt, w pipe writes, caller ra) joins run r (or starts it when r is empty); else the NSPR_E_*
 * reason r ends first (the sprite then starts the next run). */
static inline int nspr_run_join(const NsprRun* r, uint8_t fmt, uint32_t w, const void* ra) {
    if (r->q == 0) {
        return -1;
    }
    if (fmt != r->fmt) {
        return NSPR_E_FMT;
    }
    if (ra != r->ra) {
        return NSPR_E_CALLER;
    }
    if (w != r->w) {
        return NSPR_E_SLOTS;
    }
    if (r->q >= NSPR_MAX_QUADS || r->slots + w > NSPR_RUN_SLOTS) {
        return NSPR_E_FULL;
    }
    return -1;
}

/* After nspr_run_join gave -1: the sprite is added (its w slots copied to buf + r->slots by the caller first). */
static inline void nspr_run_add(NsprRun* r, uint8_t fmt, uint32_t w, const void* ra) {
    if (r->q == 0) {
        r->fmt = fmt;
        r->w = w;
        r->ra = ra;
        r->slots = 0;
    }
    r->q++;
    r->slots += w;
}

#endif
