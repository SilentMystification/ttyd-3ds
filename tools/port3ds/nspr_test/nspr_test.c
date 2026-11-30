/* Host test of the sprite-run rule (port3ds/game/gx/gx_nspr_run.h, switch nspr).
 *
 * Random GX event streams (sprites of several formats, callers and write counts; state calls; other primitives; raw
 * pipe commands) go through two models:
 *   A, the GX path: every sprite is drawn at its GXEnd as its own GX_QUADS primitive of 4 vertices;
 *   B, nspr: sprites join runs by nspr_run_join/nspr_run_add, a run is drawn when a state call, another primitive or
 *      raw commands come (gx_end_open_primitive / GXBegin / run_pending_raw in gx_pipe.c) or a sprite cannot join; a
 *      run whose writes are 4 whole vertices per sprite is one primitive of 4 x q vertices, else sprite by sprite.
 * Both draw lists are decoded to triangles (the quad expansion of gx_vsh.c's emit_tris) of vertex payloads, each
 * tagged with the state epoch it was drawn in. Pass: the two triangle streams are equal corner by corner and epoch by
 * epoch, B never draws more often than A, and runs of identical sprites draw once per NSPR_MAX_QUADS. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gx_nspr_run.h"

#define MAX_EV 6000
#define MAX_CORNERS (MAX_EV * 6 * 2)

typedef struct {
    uint32_t epoch;      /* state epoch the triangle corner was drawn in */
    uint32_t v[32];      /* the vertex's slots (payload) */
    uint32_t vs;         /* slots per vertex */
} Corner;

static Corner s_a[MAX_CORNERS], s_b[MAX_CORNERS];
static uint32_t s_na, s_nb, s_draws_a, s_draws_b;

/* slots per vertex of each test format (the conversion plan's vs) */
static const uint32_t k_vs[4] = {8, 5, 3, 6};

/* gx_vsh.c emit_tris, GX_QUADS */
static uint32_t quad_tris(uint32_t b, uint32_t n, uint16_t* ix) {
    uint32_t k = 0;
    for (uint32_t q = 0; q + 3 < n; q += 4) {
        ix[k++] = (uint16_t)(b + q), ix[k++] = (uint16_t)(b + q + 1), ix[k++] = (uint16_t)(b + q + 2);
        ix[k++] = (uint16_t)(b + q), ix[k++] = (uint16_t)(b + q + 2), ix[k++] = (uint16_t)(b + q + 3);
    }
    return k;
}

/* one GX_QUADS primitive of n vertices, vs slots each, from slots sl */
static void draw(Corner* out, uint32_t* nout, uint32_t* draws, uint32_t epoch, const uint32_t* sl, uint32_t n,
                 uint32_t vs) {
    static uint16_t ix[6 * NSPR_MAX_QUADS];
    uint32_t ni = quad_tris(0, n, ix);
    for (uint32_t k = 0; k < ni; k++) {
        Corner* c = &out[(*nout)++];
        memset(c, 0, sizeof(*c));
        c->epoch = epoch;
        c->vs = vs;
        memcpy(c->v, sl + (uint32_t)ix[k] * vs, vs * 4u);
    }
    (*draws)++;
}

typedef struct {
    int kind; /* 0 sprite, 1 state call, 2 other primitive, 3 raw commands */
    uint8_t fmt;
    const void* ra;
    uint32_t w;
    uint32_t sl[NSPR_MAX_QUAD_SLOTS];
} Ev;

static Ev s_ev[MAX_EV];

static uint32_t s_run_sl[NSPR_RUN_SLOTS];
static NsprRun s_run;
static uint32_t s_epoch_b;
static uint32_t s_ends[NSPR_E_N];

static void flush_b(int why) {
    if (s_run.q == 0) {
        return;
    }
    s_ends[why]++;
    uint32_t vs = k_vs[s_run.fmt];
    if (vs * 4u == s_run.w) {
        draw(s_b, &s_nb, &s_draws_b, s_epoch_b, s_run_sl, 4u * s_run.q, vs);
    } else {
        for (uint32_t i = 0; i < s_run.q; i++) {
            draw(s_b, &s_nb, &s_draws_b, s_epoch_b, s_run_sl + i * s_run.w, 4u, vs);
        }
    }
    s_run.q = 0;
    s_run.slots = 0;
}

static int run_case(uint32_t seed, uint32_t nev, int mode) {
    srand(seed);
    static const char* ras[3] = {"a", "b", "c"};
    for (uint32_t i = 0; i < nev; i++) {
        Ev* e = &s_ev[i];
        int r = rand() % 100;
        if (mode == 1) {
            r = 0; /* identical sprites only */
        }
        if (r < 80) {
            e->kind = 0;
            e->fmt = (uint8_t)(mode == 1 ? 0 : (rand() % 8 == 0 ? rand() % 4 : 0));
            e->ra = ras[mode == 1 ? 0 : (rand() % 10 == 0 ? rand() % 3 : 0)];
            uint32_t vs = k_vs[e->fmt];
            e->w = 4u * vs;
            if (mode != 1 && rand() % 20 == 0) {
                e->w += (uint32_t)(rand() % 3) - 1u; /* a sprite with a missing or extra write */
            }
            if (mode != 1 && rand() % 50 == 0) {
                e->w = NSPR_MAX_QUAD_SLOTS + 1u; /* too big to join: drawn alone */
            }
            uint32_t n = e->w <= NSPR_MAX_QUAD_SLOTS ? e->w : NSPR_MAX_QUAD_SLOTS;
            for (uint32_t s = 0; s < n; s++) {
                e->sl[s] = (uint32_t)rand();
            }
        } else if (r < 92) {
            e->kind = 1;
        } else if (r < 97) {
            e->kind = 2;
        } else {
            e->kind = 3;
        }
    }
    s_na = s_nb = s_draws_a = s_draws_b = 0;
    memset(&s_run, 0, sizeof(s_run));
    memset(s_ends, 0, sizeof(s_ends));
    uint32_t epoch_a = 0;
    s_epoch_b = 0;
    static uint32_t other[4 * 8] = {7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7}; /* another primitive: 4 vertices of fmt 2 */
    for (uint32_t i = 0; i < nev; i++) {
        const Ev* e = &s_ev[i];
        switch (e->kind) {
        case 0: {
            uint32_t vs = k_vs[e->fmt];
            /* A: drawn at once (the per-primitive conversion reads 4 vs slots from the start of the writes) */
            if (e->w <= NSPR_MAX_QUAD_SLOTS && e->w >= 4u * vs) {
                draw(s_a, &s_na, &s_draws_a, epoch_a, e->sl, 4u, vs);
            } else if (e->w <= NSPR_MAX_QUAD_SLOTS) {
                uint32_t pad[NSPR_MAX_QUAD_SLOTS] = {0};
                memcpy(pad, e->sl, e->w * 4u);
                draw(s_a, &s_na, &s_draws_a, epoch_a, pad, 4u, vs);
            } else {
                draw(s_a, &s_na, &s_draws_a, epoch_a, e->sl, 4u, vs);
            }
            /* B: gx_pipe.c nspr_add */
            int why = s_run.q != 0 ? nspr_run_join(&s_run, e->fmt, e->w, e->ra) : -1;
            if (s_run.q == 0 || why >= 0) {
                int x = e->w > NSPR_MAX_QUAD_SLOTS ? NSPR_X_BIG : nspr_run_starts(e->w, vs);
                if (x >= 0) {
                    flush_b(NSPR_E_PRIM); /* GXEnd: the run first, then the sprite alone, as the GX path draws it */
                    uint32_t pad[NSPR_MAX_QUAD_SLOTS] = {0};
                    memcpy(pad, e->sl, (e->w <= NSPR_MAX_QUAD_SLOTS ? e->w : NSPR_MAX_QUAD_SLOTS) * 4u);
                    draw(s_b, &s_nb, &s_draws_b, s_epoch_b, pad, 4u, vs);
                    break;
                }
                if (why >= 0) {
                    flush_b(why);
                }
            }
            memcpy(s_run_sl + s_run.slots, e->sl, e->w * 4u);
            nspr_run_add(&s_run, e->fmt, e->w, e->ra);
            break;
        }
        case 1:
            flush_b(NSPR_E_STATE);
            epoch_a++;
            s_epoch_b++;
            break;
        case 2:
            flush_b(NSPR_E_PRIM);
            draw(s_a, &s_na, &s_draws_a, epoch_a, other, 4u, k_vs[2]);
            draw(s_b, &s_nb, &s_draws_b, s_epoch_b, other, 4u, k_vs[2]);
            break;
        case 3:
            flush_b(NSPR_E_RAW);
            epoch_a++; /* raw commands may change state */
            s_epoch_b++;
            break;
        }
    }
    flush_b(NSPR_E_STATE); /* the frame's end */
    int bad = 0;
    if (s_na != s_nb) {
        printf("case %u: %u corners vs %u\n", seed, s_na, s_nb);
        return 1;
    }
    for (uint32_t k = 0; k < s_na; k++) {
        if (s_a[k].epoch != s_b[k].epoch || s_a[k].vs != s_b[k].vs ||
            memcmp(s_a[k].v, s_b[k].v, s_a[k].vs * 4u) != 0) {
            if (bad++ < 4) {
                printf("case %u: corner %u differs (epoch %u/%u)\n", seed, k, s_a[k].epoch, s_b[k].epoch);
            }
        }
    }
    if (s_draws_b > s_draws_a) {
        printf("case %u: nspr drew %u times, GX %u\n", seed, s_draws_b, s_draws_a);
        bad++;
    }
    if (mode == 1) {
        uint32_t want = (nev + NSPR_MAX_QUADS - 1) / NSPR_MAX_QUADS;
        if (s_draws_b != want || s_ends[NSPR_E_FULL] != want - 1) {
            printf("case %u: identical sprites: %u draws, want %u (full %u)\n", seed, s_draws_b, want,
                   s_ends[NSPR_E_FULL]);
            bad++;
        }
    }
    return bad != 0;
}

int main(void) {
    int fails = 0;
    uint32_t draws_a = 0, draws_b = 0;
    for (uint32_t seed = 1; seed <= 300; seed++) {
        fails += run_case(seed, 1 + (seed * 37u) % MAX_EV, 0);
        draws_a += s_draws_a;
        draws_b += s_draws_b;
    }
    for (uint32_t seed = 1000; seed < 1010; seed++) {
        fails += run_case(seed, (seed - 999u) * 300u, 1);
    }
    /* the rule's edges */
    NsprRun r = {0};
    if (nspr_run_join(&r, 1, 32, "x") != -1) {
        printf("empty run refused\n"), fails++;
    }
    nspr_run_add(&r, 1, 32, "x");
    const char* x = (const char*)r.ra;
    if (nspr_run_join(&r, 2, 32, x) != NSPR_E_FMT || nspr_run_join(&r, 1, 32, "y") != NSPR_E_CALLER ||
        nspr_run_join(&r, 1, 31, x) != NSPR_E_SLOTS || nspr_run_join(&r, 1, 32, x) != -1) {
        printf("join rule\n"), fails++;
    }
    r.q = NSPR_MAX_QUADS;
    if (nspr_run_join(&r, 1, 32, x) != NSPR_E_FULL) {
        printf("full (sprites)\n"), fails++;
    }
    r.q = 1;
    r.slots = NSPR_RUN_SLOTS - 31u;
    if (nspr_run_join(&r, 1, 32, x) != NSPR_E_FULL) {
        printf("full (slots)\n"), fails++;
    }
    if (4u * NSPR_MAX_QUADS > 4096u) {
        printf("a run is larger than the immediate path's 4096 vertices\n"), fails++;
    }
    printf("nspr_test: %s (random streams: %u GX draws, %u nspr draws)\n", fails ? "FAIL" : "all checks passed",
           draws_a, draws_b);
    return fails != 0;
}
