/* Retained objects (switch nanim; docs/archive/PORT_3DS_NATIVE_RENDER.md): the mesh bake.
 *
 * Game-agnostic and platform-free (the host test tools/port3ds/nanim_test builds this file as it is): a set of GX
 * primitives given as their per-vertex index writes (the u16 values a GXBegin/GXEnd primitive sends through the
 * pipe, `slots` per vertex) becomes
 *   - a table of unique vertices (each a tuple of `slots` u16 values, first use order), and
 *   - a u16 triangle list into that table, in the order and winding the immediate path (gx_vsh.c emit_tris) gives
 *     the same primitives,
 * so the GPU draws the same triangles from fewer converted vertices. The tuples are kept as u16 (gx_nobj.c widens
 * them to pipe slots, the form gx_pipe.c's conversion plan reads, at each draw). No divide or modulo by a variable:
 * the hash table is a power of two indexed by mask. */
#include "gx_nobj_bake.h"

#include <stdlib.h>
#include <string.h>

static uint32_t tris_of(uint8_t prim, uint32_t n) {
    switch (prim) {
    case NOBJ_PRIM_QUADS: return (n >> 2) * 2u;
    case NOBJ_PRIM_TRIANGLES: return (n * 0xAAABu) >> 17; /* n / 3 for n < 2^16 */
    case NOBJ_PRIM_TRIANGLESTRIP:
    case NOBJ_PRIM_TRIANGLEFAN: return n >= 3 ? n - 2u : 0u;
    default: return 0;
    }
}

/* The triangle list of one primitive of n vertices whose k-th vertex is vid[k], as emit_tris orders it. */
static uint16_t* emit(uint8_t prim, const uint16_t* vid, uint32_t n, uint16_t* ix) {
    switch (prim) {
    case NOBJ_PRIM_QUADS:
        for (uint32_t q = 0; q + 3 < n; q += 4) {
            *ix++ = vid[q], *ix++ = vid[q + 1], *ix++ = vid[q + 2];
            *ix++ = vid[q], *ix++ = vid[q + 2], *ix++ = vid[q + 3];
        }
        break;
    case NOBJ_PRIM_TRIANGLES:
        for (uint32_t q = 0; q + 2 < n; q += 3) {
            *ix++ = vid[q], *ix++ = vid[q + 1], *ix++ = vid[q + 2];
        }
        break;
    case NOBJ_PRIM_TRIANGLESTRIP:
        for (uint32_t q = 0; q + 2 < n; q++) {
            if (q & 1) {
                *ix++ = vid[q + 1], *ix++ = vid[q], *ix++ = vid[q + 2];
            } else {
                *ix++ = vid[q], *ix++ = vid[q + 1], *ix++ = vid[q + 2];
            }
        }
        break;
    case NOBJ_PRIM_TRIANGLEFAN:
        for (uint32_t q = 1; q + 1 < n; q++) {
            *ix++ = vid[0], *ix++ = vid[q], *ix++ = vid[q + 1];
        }
        break;
    default: break;
    }
    return ix;
}

static uint32_t tuple_hash(const uint16_t* t, uint32_t slots) {
    uint32_t h = 0x811C9DC5u;
    for (uint32_t i = 0; i < slots; i++) {
        h = (h ^ t[i]) * 0x01000193u;
    }
    return h ^ (h >> 15);
}

NobjMesh* nobj_bake_mesh(uint8_t prim, const uint16_t* tuples, uint32_t slots, const uint16_t* counts, uint32_t nprims,
                         uint32_t* why) {
    *why = 0;
    if (slots == 0 || slots > NOBJ_MAX_SLOTS || nprims == 0) {
        *why = NOBJ_W_SHAPE;
        return NULL;
    }
    uint32_t total = 0, ntri = 0;
    for (uint32_t p = 0; p < nprims; p++) {
        if (counts[p] > NOBJ_MAX_PRIM_VERTS) {
            *why = NOBJ_W_SIZE;
            return NULL;
        }
        total += counts[p];
        ntri += tris_of(prim, counts[p]);
    }
    if (total == 0 || ntri == 0 || total > NOBJ_MAX_SENT || ntri * 3u > NOBJ_MAX_IDX) {
        *why = total == 0 || ntri == 0 ? NOBJ_W_SHAPE : NOBJ_W_SIZE;
        return NULL;
    }
    uint32_t cap = 16;
    while (cap < total * 2u) {
        cap <<= 1;
    }
    uint32_t* tab = malloc(cap * sizeof(uint32_t)); /* unique vertex + 1, 0 empty */
    uint16_t* uniq = malloc((size_t)total * slots * sizeof(uint16_t));
    uint16_t* vid = malloc((size_t)total * sizeof(uint16_t));
    uint16_t* idx = malloc((size_t)ntri * 3u * sizeof(uint16_t));
    NobjMesh* m = malloc(sizeof(NobjMesh));
    if (tab == NULL || uniq == NULL || vid == NULL || idx == NULL || m == NULL) {
        free(tab), free(uniq), free(vid), free(idx), free(m);
        *why = NOBJ_W_MEM;
        return NULL;
    }
    memset(tab, 0, cap * sizeof(uint32_t));
    uint32_t nu = 0;
    for (uint32_t v = 0; v < total; v++) {
        const uint16_t* t = tuples + (size_t)v * slots;
        uint32_t h = tuple_hash(t, slots) & (cap - 1u);
        for (;;) {
            uint32_t e = tab[h];
            if (e == 0) {
                if (nu == NOBJ_MAX_BAKE_VERTS) {
                    free(tab), free(uniq), free(vid), free(idx), free(m);
                    *why = NOBJ_W_SIZE;
                    return NULL;
                }
                memcpy(uniq + (size_t)nu * slots, t, slots * sizeof(uint16_t));
                tab[h] = ++nu;
                vid[v] = (uint16_t)(nu - 1u);
                break;
            }
            if (memcmp(uniq + (size_t)(e - 1u) * slots, t, slots * sizeof(uint16_t)) == 0) {
                vid[v] = (uint16_t)(e - 1u);
                break;
            }
            h = (h + 1u) & (cap - 1u);
        }
    }
    uint16_t* ix = idx;
    for (uint32_t p = 0, at = 0; p < nprims; at += counts[p], p++) {
        ix = emit(prim, vid + at, counts[p], ix);
    }
    free(tab);
    free(vid);
    uint16_t* shrunk = realloc(uniq, (size_t)nu * slots * sizeof(uint16_t));
    if (shrunk != NULL) {
        uniq = shrunk;
    }
    m->prim = prim;
    m->slots = slots;
    m->nverts = nu;
    m->nidx = (uint32_t)(ix - idx);
    m->src_verts = total;
    m->tuples = uniq;
    m->idx = idx;
    for (uint32_t s = 0; s < NOBJ_MAX_SLOTS; s++) {
        m->rng[s] = (NobjRange){0xFFFFu, 0, 0xFFFFu, 0};
    }
    for (uint32_t v = 0; v < nu; v++) {
        const uint16_t* t = uniq + (size_t)v * slots;
        for (uint32_t s = 0; s < slots; s++) {
            NobjRange* r = &m->rng[s];
            const uint16_t x = t[s], b = x & 0xFFu;
            r->lo16 = x < r->lo16 ? x : r->lo16;
            r->hi16 = x > r->hi16 ? x : r->hi16;
            r->lo8 = b < r->lo8 ? b : r->lo8;
            r->hi8 = b > r->hi8 ? b : r->hi8;
        }
    }
    return m;
}

void (*nobj_free_hook)(void);

void nobj_free_mesh(NobjMesh* m) {
    if (m != NULL) {
        if (nobj_free_hook != NULL) {
            nobj_free_hook();
        }
        free(m->tuples);
        free(m->idx);
        free(m);
    }
}

uint32_t nobj_ref_tris(uint8_t prim, const uint16_t* counts, uint32_t nprims, uint16_t* ix) {
    uint16_t* s = ix;
    static uint16_t seq[NOBJ_MAX_PRIM_VERTS];
    if (seq[1] == 0) {
        for (uint32_t i = 0; i < NOBJ_MAX_PRIM_VERTS; i++) {
            seq[i] = (uint16_t)i;
        }
    }
    uint32_t at = 0;
    for (uint32_t p = 0; p < nprims; p++) {
        uint16_t* b = ix;
        ix = emit(prim, seq, counts[p], ix);
        for (uint16_t* q = b; q < ix; q++) {
            *q = (uint16_t)(*q + at); /* the primitive's own vertices, numbered over the whole set */
        }
        at += counts[p];
    }
    return (uint32_t)(ix - s);
}
