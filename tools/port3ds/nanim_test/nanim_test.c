/* Host test of the nanim mesh bake (port3ds/game/gx/gx_nobj_bake.c), the owner's identity rule for nanim: the baked
 * draw and the GX path's draw of the same primitives, each decoded to an ordered list of triangles whose corners are
 * the vertices' attribute values, must be equal.
 *
 * The GX side is decoded the way the port's immediate path draws a primitive: every sent vertex is converted (here:
 * its tuple looked up in synthetic attribute arrays) and emit_tris' triangle order and winding applied per primitive.
 * The baked side: the unique vertices converted once, the baked triangle list. Cases: random fan sets with shared
 * tuples (the TTYD character case), strips, triangles, quads, degenerate sizes, and the bake's refusals.
 *
 *   tools/port3ds/nanim_test/build.sh   (then build/nanim_test/nanim_test; exit 0 = pass) */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gx_nobj_bake.h"

static uint32_t s_rng = 12345;
static uint32_t rnd(void) {
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return s_rng;
}

/* the decoded value of a vertex: each slot's index into its own attribute array of 32-bit values */
static uint32_t s_attr[NOBJ_MAX_SLOTS][65536];

static void corner(const uint16_t* t, uint32_t slots, uint32_t* out) {
    for (uint32_t s = 0; s < slots; s++) {
        out[s] = s_attr[s][t[s]];
    }
}

/* emit_tris (gx_vsh.c) as the immediate path applies it to one primitive of n sent vertices b..b+n-1 */
static uint32_t gx_tris(uint8_t prim, uint32_t b, uint32_t n, uint32_t* ix) {
    uint32_t* s = ix;
    switch (prim) {
    case NOBJ_PRIM_QUADS:
        for (uint32_t q = 0; q + 3 < n; q += 4) {
            *ix++ = b + q, *ix++ = b + q + 1, *ix++ = b + q + 2;
            *ix++ = b + q, *ix++ = b + q + 2, *ix++ = b + q + 3;
        }
        break;
    case NOBJ_PRIM_TRIANGLES:
        for (uint32_t q = 0; q + 2 < n; q += 3) {
            *ix++ = b + q, *ix++ = b + q + 1, *ix++ = b + q + 2;
        }
        break;
    case NOBJ_PRIM_TRIANGLESTRIP:
        for (uint32_t q = 0; q + 2 < n; q++) {
            if (q & 1) {
                *ix++ = b + q + 1, *ix++ = b + q, *ix++ = b + q + 2;
            } else {
                *ix++ = b + q, *ix++ = b + q + 1, *ix++ = b + q + 2;
            }
        }
        break;
    case NOBJ_PRIM_TRIANGLEFAN:
        for (uint32_t q = 1; q + 1 < n; q++) {
            *ix++ = b, *ix++ = b + q, *ix++ = b + q + 1;
        }
        break;
    }
    return (uint32_t)(ix - s);
}

static int s_fail;

/* one case: returns 1 when the bake was made (and checked) */
static int run_case(const char* name, uint8_t prim, const uint16_t* tuples, uint32_t slots, const uint16_t* counts,
                    uint32_t nprims, int expect_bake) {
    uint32_t why = 0;
    NobjMesh* m = nobj_bake_mesh(prim, tuples, slots, counts, nprims, &why);
    if (m == NULL) {
        if (expect_bake) {
            printf("FAIL %s: not baked (why %u)\n", name, why);
            s_fail++;
        }
        return 0;
    }
    if (!expect_bake) {
        printf("FAIL %s: baked, expected a refusal\n", name);
        s_fail++;
        nobj_free_mesh(m);
        return 0;
    }
    uint32_t total = 0;
    for (uint32_t p = 0; p < nprims; p++) {
        total += counts[p];
    }
    uint32_t* gi = malloc((size_t)total * 6 * sizeof(uint32_t) + 16);
    uint32_t ng = 0;
    for (uint32_t p = 0, at = 0; p < nprims; at += counts[p], p++) {
        ng += gx_tris(prim, at, counts[p], gi + ng);
    }
    uint16_t* ri = malloc((size_t)total * 6 * sizeof(uint16_t) + 16);
    uint32_t nr = nobj_ref_tris(prim, counts, nprims, ri);
    int bad = 0;
    if (ng != m->nidx || nr != ng) {
        printf("FAIL %s: %u indices baked, GX %u, reference %u\n", name, m->nidx, ng, nr);
        bad = 1;
    }
    for (uint32_t i = 0; !bad && i < ng; i++) {
        uint32_t a[NOBJ_MAX_SLOTS], b[NOBJ_MAX_SLOTS];
        if (m->idx[i] >= m->nverts || ri[i] != gi[i]) {
            printf("FAIL %s: index %u out of range or reference differs\n", name, i);
            bad = 1;
            break;
        }
        corner(m->tuples + (size_t)m->idx[i] * slots, slots, a);
        corner(tuples + (size_t)gi[i] * slots, slots, b);
        if (memcmp(a, b, slots * 4) != 0) {
            printf("FAIL %s: triangle %u corner %u differs\n", name, i / 3, i % 3);
            bad = 1;
        }
    }
    /* unique: no two baked vertices equal */
    for (uint32_t i = 0; !bad && i + 1 < m->nverts && m->nverts < 3000; i++) {
        for (uint32_t j = i + 1; j < m->nverts; j++) {
            if (memcmp(m->tuples + (size_t)i * slots, m->tuples + (size_t)j * slots, slots * 2) == 0) {
                printf("FAIL %s: vertices %u and %u are the same tuple\n", name, i, j);
                bad = 1;
                break;
            }
        }
    }
    if (!bad) {
        printf("ok   %-28s %4u prims, %5u sent vertices -> %5u unique, %5u indices\n", name, nprims, total, m->nverts,
               m->nidx);
    }
    s_fail += bad;
    free(gi);
    free(ri);
    nobj_free_mesh(m);
    return 1;
}

/* a random set like a character shape draw: nprims fans of 3..maxn vertices over a pool of `pool` positions, with
 * normals, colours and texcoords that mostly follow the position (shared corners) and sometimes split (seams) */
static void random_case(const char* name, uint8_t prim, uint32_t slots, uint32_t nprims, uint32_t maxn, uint32_t pool) {
    uint16_t* counts = malloc(nprims * sizeof(uint16_t));
    uint32_t total = 0;
    for (uint32_t p = 0; p < nprims; p++) {
        uint32_t n = 3 + rnd() % (maxn - 2);
        if (prim == NOBJ_PRIM_QUADS) {
            n = (n + 3) & ~3u;
        } else if (prim == NOBJ_PRIM_TRIANGLES) {
            n = n - n % 3 + 3;
        }
        counts[p] = (uint16_t)n;
        total += n;
    }
    uint16_t* t = malloc((size_t)total * slots * sizeof(uint16_t));
    for (uint32_t v = 0; v < total; v++) {
        uint32_t pos = rnd() % pool;
        t[v * slots] = (uint16_t)pos;
        for (uint32_t s = 1; s < slots; s++) {
            t[v * slots + s] = (uint16_t)((rnd() & 7) == 0 ? rnd() % pool : pos + s);
        }
    }
    run_case(name, prim, t, slots, counts, nprims, 1);
    free(t);
    free(counts);
}

int main(void) {
    for (uint32_t s = 0; s < NOBJ_MAX_SLOTS; s++) {
        for (uint32_t i = 0; i < 65536; i++) {
            s_attr[s][i] = rnd();
        }
    }
    /* a quad as two fans' worth: fan 0,1,2,3 */
    {
        const uint16_t t[] = {0, 0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3};
        const uint16_t c[] = {4};
        run_case("one fan quad", NOBJ_PRIM_TRIANGLEFAN, t, 3, c, 1, 1);
    }
    /* two fans sharing an edge: shared vertices dedup, order kept */
    {
        const uint16_t t[] = {0, 0, 0, 1, 1, 1, 2, 2, 2, 2, 2, 2, 1, 1, 1, 3, 3, 3};
        const uint16_t c[] = {3, 3};
        run_case("two fans shared edge", NOBJ_PRIM_TRIANGLEFAN, t, 3, c, 2, 1);
    }
    /* a seam: same position, other texcoord, stays two vertices */
    {
        const uint16_t t[] = {0, 0, 0, 5, 1, 1, 1, 5, 2, 2, 2, 5, 0, 0, 0, 6, 2, 2, 2, 5, 3, 3, 3, 5};
        const uint16_t c[] = {3, 3};
        run_case("seam", NOBJ_PRIM_TRIANGLEFAN, t, 4, c, 2, 1);
    }
    /* degenerate fans (fewer than 3 vertices draw nothing) between real ones */
    {
        const uint16_t t[] = {0, 0, 0, 1, 1, 1, 9, 9, 9, 0, 0, 0, 1, 1, 1, 2, 2, 2};
        const uint16_t c[] = {2, 1, 3};
        run_case("degenerate fans", NOBJ_PRIM_TRIANGLEFAN, t, 3, c, 3, 1);
    }
    random_case("fans 3 slots", NOBJ_PRIM_TRIANGLEFAN, 3, 300, 10, 400);
    random_case("fans 4 slots (1 tex)", NOBJ_PRIM_TRIANGLEFAN, 4, 600, 12, 900);
    random_case("fans 6 slots (3 tex)", NOBJ_PRIM_TRIANGLEFAN, 6, 200, 8, 300);
    random_case("fans long", NOBJ_PRIM_TRIANGLEFAN, 4, 20, 150, 2000);
    random_case("strips", NOBJ_PRIM_TRIANGLESTRIP, 4, 100, 20, 500);
    random_case("triangles", NOBJ_PRIM_TRIANGLES, 4, 100, 20, 500);
    random_case("quads", NOBJ_PRIM_QUADS, 4, 100, 20, 500);
    /* refusals */
    {
        const uint16_t t[] = {0, 0, 0, 1, 1, 1};
        const uint16_t c[] = {2};
        run_case("refuse: no triangle", NOBJ_PRIM_TRIANGLEFAN, t, 3, c, 1, 0);
        run_case("refuse: 7 slots", NOBJ_PRIM_TRIANGLEFAN, t, 7, c, 1, 0);
    }
    {
        uint32_t n = NOBJ_MAX_BAKE_VERTS + 1;
        uint16_t* t = calloc((size_t)n * 3, sizeof(uint16_t));
        for (uint32_t v = 0; v < n; v++) {
            t[v * 3] = (uint16_t)v; /* all different */
        }
        uint16_t c[2] = {(uint16_t)(n - 3), 3};
        run_case("refuse: too many vertices", NOBJ_PRIM_TRIANGLEFAN, t, 3, c, 2, 0);
        free(t);
    }
    printf(s_fail ? "nanim_test: %d FAILED\n" : "nanim_test: all passed\n", s_fail);
    return s_fail != 0;
}
