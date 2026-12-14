/* Retained class records, the pure parts (switch nmap, stage 1b; docs/archive/PORT_3DS_NATIVE_RENDER.md). No GX, no
 * libctru: host test in tools/port3ds/gx_ret_test/.
 *
 * Context table: the GX words an item's class state depends on and the item does not write (pixel engine, fog,
 * scissor, viewport, EFB size, TEV registers and konst colours 1-3, swap tables, the second colour channel), interned
 * to an id (a serial: never reused for another context). It is looked up only when the state outside the items may have changed (a setter marked a class
 * dirty, or another draw built the state); between two items that leave those words alone the id stays.
 *
 * Item slots: per item, a few (context id, konst colour 0, epoch) -> record entries; replaced round robin. */
#ifndef GX_RET_CLS_H
#define GX_RET_CLS_H

#include <stdint.h>
#include <string.h>

#define GXRC_CTX_W 44u   /* context key words */
#define GXRC_CTX_CAP 64u /* contexts kept; a full table replaces one round robin */

/* A context's id is a serial never given twice: an entry replaced and added again gets a new one, so an item's
 * slot keyed by an old id can never match another context. */
typedef struct {
    uint32_t key[GXRC_CTX_CAP][GXRC_CTX_W];
    uint32_t hash[GXRC_CTX_CAP];
    uint32_t id[GXRC_CTX_CAP];
    uint32_t n, rr, serial;
    uint32_t last;     /* the entry of the last lookup + 1 */
    uint32_t replaced; /* entries replaced (counter) */
} GxrcCtxTab;

static inline uint32_t gxrc_hash(const uint32_t* k, uint32_t n) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++) {
        h = (h ^ k[i]) * 16777619u;
    }
    return h ^ (h >> 15);
}

/* The id (nonzero) of key. The last entry is tried first; a new key takes a free entry or replaces one round robin. */
static inline uint32_t gxrc_ctx_id(GxrcCtxTab* t, const uint32_t* key) {
    if (t->last != 0 && memcmp(t->key[t->last - 1], key, GXRC_CTX_W * 4) == 0) {
        return t->id[t->last - 1];
    }
    uint32_t h = gxrc_hash(key, GXRC_CTX_W);
    for (uint32_t i = 0; i < t->n; i++) {
        if (t->hash[i] == h && memcmp(t->key[i], key, GXRC_CTX_W * 4) == 0) {
            t->last = i + 1;
            return t->id[i];
        }
    }
    uint32_t i;
    if (t->n < GXRC_CTX_CAP) {
        i = t->n++;
    } else {
        i = t->rr++ % GXRC_CTX_CAP;
        t->replaced++;
    }
    memcpy(t->key[i], key, GXRC_CTX_W * 4);
    t->hash[i] = h;
    if (++t->serial == 0) {
        t->serial = 1;
    }
    t->id[i] = t->serial;
    t->last = i + 1;
    return t->serial;
}

#define GXRC_SLOTS 4u
typedef struct {
    uint32_t ctx[GXRC_SLOTS];
    uint32_t kc[GXRC_SLOTS];
    uint32_t epoch[GXRC_SLOTS];
    void* rec[GXRC_SLOTS];
    uint32_t next;
} GxrcSlots;

/* The record kept for (ctx, kc) in this epoch, or NULL. */
static inline void* gxrc_find(const GxrcSlots* s, uint32_t ctx, uint32_t kc, uint32_t epoch) {
    for (uint32_t i = 0; i < GXRC_SLOTS; i++) {
        if (s->ctx[i] == ctx && s->kc[i] == kc && s->epoch[i] == epoch && s->rec[i] != NULL) {
            return s->rec[i];
        }
    }
    return NULL;
}

/* Keeps rec for (ctx, kc, epoch): over an entry of an older epoch or the same key, else round robin. */
static inline void gxrc_put(GxrcSlots* s, uint32_t ctx, uint32_t kc, uint32_t epoch, void* rec) {
    uint32_t j = GXRC_SLOTS;
    for (uint32_t i = 0; i < GXRC_SLOTS; i++) {
        if (s->epoch[i] != epoch || s->rec[i] == NULL || (s->ctx[i] == ctx && s->kc[i] == kc)) {
            j = i;
            break;
        }
    }
    if (j == GXRC_SLOTS) {
        j = s->next++ % GXRC_SLOTS;
    }
    s->ctx[j] = ctx;
    s->kc[j] = kc;
    s->epoch[j] = epoch;
    s->rec[j] = rec;
}

#endif
