/* Host test of gx_ret_delta.h: a delta baked on the two scratch patterns does to any state what the calls do. */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gx_ret_cls.h"
#include "gx_ret_delta.h"

/* a mock state with the kinds of fields GxState has */
typedef struct {
    uint8_t num, flags[3];
    uint8_t stage[16][7]; /* 112 bytes: u8 fields across word edges */
    float mtx[3][4];
    uint32_t ptr[4];
    uint16_t half[6];
    uint32_t version;
    uint8_t tail[20];
} St;
_Static_assert(sizeof(St) % 4 == 0, "words");

static int g_fail;
#define CHECK(c, ...)                         \
    do {                                      \
        if (!(c)) {                           \
            printf("FAIL %d: ", __LINE__);    \
            printf(__VA_ARGS__);              \
            printf("\n");                     \
            g_fail++;                         \
        }                                     \
    } while (0)

static uint32_t rng = 12345;
static uint32_t rnd(void) {
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}
static void fill_rand(void* p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        ((uint8_t*)p)[i] = (uint8_t)rnd();
    }
}

/* setters: the compare-and-return form (SAME) and plain stores; version bumped as the port's touch() does */
static void set_stage(St* s, int i, const uint8_t v[7]) {
    if (memcmp(s->stage[i], v, 7) == 0) {
        return;
    }
    memcpy(s->stage[i], v, 7);
    s->version++;
}
static void fn_material(St* s) {
    static const uint8_t a[7] = {1, 2, 3, 0, 0xA5, 0xFF, 9}, b[7] = {0, 0, 0, 0, 0, 0, 0};
    s->num = 2;
    set_stage(s, 0, a);
    set_stage(s, 1, b);
    s->mtx[1][2] = 0.5f;
    s->mtx[0][0] = 1.0f;
    s->ptr[2] = 0xDEADBEEFu;
    s->half[3] = 0x00A5;
    s->flags[1] = 0; /* a byte written with pattern A's value */
    s->tail[19] = 0xA5; /* and with pattern B's */
    s->version++;
}
static void fn_dependent(St* s) {
    s->num = 3;
    s->tail[0] = (uint8_t)(s->tail[1] + 1); /* reads a byte it does not write */
}
static void fn_none(St* s) { s->version++; }

typedef void (*Fn)(St*);

static uint32_t bake(Fn fn, uint8_t* skip, uint32_t* out, uint32_t cap, int* why) {
    St a, b;
    uint32_t dep = 0;
    memset(&a, GXRD_PAT_A, sizeof(a));
    fn(&a);
    memset(&b, GXRD_PAT_B, sizeof(b));
    fn(&b);
    return gxrd_build((const uint8_t*)&a, (const uint8_t*)&b, sizeof(St), skip, out, cap, why, &dep);
}

int main(void) {
    uint8_t skip[sizeof(St)];
    memset(skip, 0, sizeof(skip));
    memset(skip + offsetof(St, version), 1, 4);
    uint32_t d[512];
    int why;

    /* 1. the delta applied to random states equals the calls run on them (all bytes but the version) */
    uint32_t nw = bake(fn_material, skip, d, 512, &why);
    CHECK(nw > 0 && why == 0, "material bake: nw %u why %d", nw, why);
    for (int t = 0; t < 2000; t++) {
        St ref, nat;
        fill_rand(&ref, sizeof(ref));
        if (t & 1) { /* half the states already hold some of the values (the setters' early return) */
            ref.num = 2;
            ref.stage[1][3] = 0;
        }
        nat = ref;
        fn_material(&ref);
        gxrd_apply((uint32_t*)&nat, d, nw);
        nat.version = ref.version;
        CHECK(memcmp(&ref, &nat, sizeof(St)) == 0, "material: state %d differs", t);
    }
    /* 2. a second apply changes nothing; the first one on a state already equal neither */
    {
        St s;
        fill_rand(&s, sizeof(s));
        CHECK(gxrd_apply((uint32_t*)&s, d, nw) == 1, "first apply changes");
        CHECK(gxrd_apply((uint32_t*)&s, d, nw) == 0, "second apply changes nothing");
    }
    /* 3. bytes not written are kept: the marks cover exactly the written fields */
    {
        uint8_t mark[sizeof(St)];
        memset(mark, 0, sizeof(mark));
        gxrd_mark(d, nw, mark);
        CHECK(mark[offsetof(St, num)] && mark[offsetof(St, flags) + 1] && !mark[offsetof(St, flags)] &&
                  !mark[offsetof(St, flags) + 2], "num / flags marks");
        CHECK(mark[offsetof(St, stage) + 7 + 3] && !mark[offsetof(St, stage) + 14], "stage marks");
        CHECK(mark[offsetof(St, tail) + 19] && !mark[offsetof(St, tail)], "tail marks");
        int vm = 0;
        for (int k = 0; k < 4; k++) {
            vm |= mark[offsetof(St, version) + k];
        }
        CHECK(!vm, "the version is never in the delta");
    }
    /* 4. dependent calls are refused */
    nw = bake(fn_dependent, skip, d, 512, &why);
    CHECK(nw == 0 && why == 1, "dependent: nw %u why %d", nw, why);
    /* ...unless the byte they compute is skipped */
    {
        uint8_t sk2[sizeof(St)];
        memcpy(sk2, skip, sizeof(sk2));
        sk2[offsetof(St, tail)] = 1;
        nw = bake(fn_dependent, sk2, d, 512, &why);
        CHECK(nw > 0 && why == 0, "dependent, skipped: nw %u why %d", nw, why);
    }
    /* 5. nothing written: empty, not refused */
    nw = bake(fn_none, skip, d, 512, &why);
    CHECK(nw == 0 && why == 0, "none: nw %u why %d", nw, why);
    /* 6. out of room */
    nw = bake(fn_material, skip, d, 5, &why);
    CHECK(nw == 0 && why == 2, "room: nw %u why %d", nw, why);
    /* 7. touches: the delta writes a selected byte or not (stage 1b's context words) */
    nw = bake(fn_material, skip, d, 512, &why);
    {
        uint8_t sel[sizeof(St)];
        memset(sel, 0, sizeof(sel));
        sel[offsetof(St, flags)] = 1; /* not written (flags[1] is) */
        sel[offsetof(St, tail)] = 1;
        CHECK(gxrd_touches(d, nw, sel) == 0, "touches: unwritten bytes");
        sel[offsetof(St, flags) + 1] = 1;
        CHECK(gxrd_touches(d, nw, sel) == 1, "touches: flags[1]");
        memset(sel, 0, sizeof(sel));
        sel[offsetof(St, tail) + 19] = 1;
        CHECK(gxrd_touches(d, nw, sel) == 1, "touches: tail[19]");
        memset(sel, 0, sizeof(sel));
        memset(sel + offsetof(St, version), 1, 4);
        CHECK(gxrd_touches(d, nw, sel) == 0, "touches: version never");
        CHECK(gxrd_touches(d, 0, sel) == 0, "touches: empty delta");
    }
    /* 8. context table: equal keys one id, different keys different ids, a full table cleared (0) */
    {
        static GxrcCtxTab t;
        memset(&t, 0, sizeof(t));
        uint32_t k[GXRC_CTX_W], ids[GXRC_CTX_CAP];
        for (uint32_t i = 0; i < GXRC_CTX_CAP; i++) {
            memset(k, 0, sizeof(k));
            k[i % GXRC_CTX_W] = i + 1;
            k[GXRC_CTX_W - 1] ^= i << 8;
            ids[i] = gxrc_ctx_id(&t, k);
            CHECK(ids[i] == i + 1, "ctx new id %u: %u", i, ids[i]);
        }
        for (uint32_t r = 0; r < 3; r++) {
            for (uint32_t i = 0; i < GXRC_CTX_CAP; i++) {
                uint32_t j = (i * 7 + r) % GXRC_CTX_CAP;
                memset(k, 0, sizeof(k));
                k[j % GXRC_CTX_W] = j + 1;
                k[GXRC_CTX_W - 1] ^= j << 8;
                CHECK(gxrc_ctx_id(&t, k) == ids[j], "ctx same key %u", j);
                CHECK(gxrc_ctx_id(&t, k) == ids[j], "ctx same key again (last) %u", j);
            }
        }
        /* full: a new key replaces entry 0 round robin, with a new id; the replaced key comes back with another one */
        memset(k, 0xEE, sizeof(k));
        uint32_t idn = gxrc_ctx_id(&t, k);
        CHECK(idn == GXRC_CTX_CAP + 1 && t.replaced == 1, "ctx full: new id %u replaced %u", idn, t.replaced);
        CHECK(gxrc_ctx_id(&t, k) == idn, "ctx full: same key again");
        memset(k, 0, sizeof(k));
        k[0] = 1; /* entry 0's old key */
        uint32_t ido = gxrc_ctx_id(&t, k);
        CHECK(ido != ids[0] && ido == GXRC_CTX_CAP + 2, "ctx replaced key: fresh id %u", ido);
        memset(k, 0, sizeof(k));
        k[5] = 6; /* an entry not replaced keeps its id */
        k[GXRC_CTX_W - 1] ^= 5u << 8;
        CHECK(gxrc_ctx_id(&t, k) == ids[5], "ctx kept entry keeps its id");
    }
    /* 9. item slots: kept per (ctx, kc, epoch), an older epoch reused first, else round robin */
    {
        GxrcSlots s;
        memset(&s, 0, sizeof(s));
        int recs[8];
        CHECK(gxrc_find(&s, 0, 0, 0) == NULL, "slots: empty finds nothing (ctx 0, epoch 0)");
        gxrc_put(&s, 3, 0xFFFFFFFFu, 1, &recs[0]);
        gxrc_put(&s, 4, 0xFFFFFFFFu, 1, &recs[1]);
        CHECK(gxrc_find(&s, 3, 0xFFFFFFFFu, 1) == &recs[0] && gxrc_find(&s, 4, 0xFFFFFFFFu, 1) == &recs[1], "slots: two");
        CHECK(gxrc_find(&s, 3, 0x80FFFFFFu, 1) == NULL, "slots: kc is part of the key");
        CHECK(gxrc_find(&s, 3, 0xFFFFFFFFu, 2) == NULL, "slots: another epoch");
        gxrc_put(&s, 3, 0xFFFFFFFFu, 1, &recs[2]);
        CHECK(gxrc_find(&s, 3, 0xFFFFFFFFu, 1) == &recs[2], "slots: same key replaced");
        gxrc_put(&s, 5, 1, 1, &recs[3]);
        gxrc_put(&s, 6, 1, 1, &recs[4]);
        gxrc_put(&s, 7, 1, 1, &recs[5]); /* full: round robin over entry 0 */
        CHECK(gxrc_find(&s, 7, 1, 1) == &recs[5] && gxrc_find(&s, 3, 0xFFFFFFFFu, 1) == NULL, "slots: round robin");
        gxrc_put(&s, 9, 1, 2, &recs[6]); /* a newer epoch takes the first older entry */
        CHECK(gxrc_find(&s, 9, 1, 2) == &recs[6], "slots: newer epoch");
        int n1 = 0;
        for (int i = 0; i < 4; i++) {
            n1 += gxrc_find(&s, (uint32_t)(4 + i), i == 0 ? 0xFFFFFFFFu : 1, 1) != NULL;
        }
        CHECK(n1 == 3, "slots: three of epoch 1 left (%d)", n1);
    }
    if (g_fail) {
        printf("%d checks failed\n", g_fail);
        return 1;
    }
    printf("gx_ret_test: all checks passed\n");
    return 0;
}
