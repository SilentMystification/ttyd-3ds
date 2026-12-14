/* Retained GX state deltas: the bytes a run of GX calls writes, as masked words (switch nmap,
 * docs/archive/PORT_3DS_NATIVE_RENDER.md). Pure code on byte buffers: no GX, no libctru (host test in
 * tools/port3ds/gx_ret_test/).
 *
 * A bake runs the calls twice, on two scratch states filled with different patterns (A, B). A byte is written when
 * it differs from its pattern after either run; a written byte whose two results differ was computed from state the
 * calls read without writing it ("dependent": the delta is refused). So the delta holds every byte the calls write,
 * with the value they write, whatever the state before them; applying it is what the calls do to the state.
 *
 * Layout: runs of consecutive words, each a header (first word << 16 | count) then count (mask, value) pairs, value
 * already masked. Apply: per word, (old & ~mask) | value, stored only when it differs. */
#ifndef GX_RET_DELTA_H
#define GX_RET_DELTA_H

#include <stdint.h>
#include <string.h>

#define GXRD_PAT_A 0x00u
#define GXRD_PAT_B 0xA5u

/* Builds the delta of nbytes (a multiple of 4, at most 65535 words) from the states after run A and run B (each
 * started from its pattern). skip[i] != 0: byte i is never part of the delta (the state version, excluded regions;
 * NULL: none). Returns the words written to out (at most cap), or 0 with *why set: 1 dependent, 2 out of room.
 * *dep_byte: the first dependent byte (for the log). An empty delta returns 0 with *why 0. */
static inline uint32_t gxrd_build(const uint8_t* post_a, const uint8_t* post_b, uint32_t nbytes, const uint8_t* skip,
                                  uint32_t* out, uint32_t cap, int* why, uint32_t* dep_byte) {
    uint32_t nw = nbytes >> 2, used = 0, run_hdr = 0, run_n = 0;
    int in_run = 0;
    *why = 0;
    for (uint32_t w = 0; w < nw; w++) {
        uint8_t mb[4], vb[4];
        uint32_t any = 0;
        for (uint32_t k = 0; k < 4; k++) {
            uint32_t i = w * 4 + k;
            uint8_t a = post_a[i], b = post_b[i];
            uint32_t wr = (skip == NULL || skip[i] == 0) && (a != GXRD_PAT_A || b != GXRD_PAT_B);
            if (wr && a != b) {
                *why = 1;
                *dep_byte = i;
                return 0;
            }
            mb[k] = wr ? 0xFFu : 0;
            vb[k] = wr ? a : 0;
            any |= wr;
        }
        if (!any) {
            if (in_run) {
                out[run_hdr] |= run_n;
                in_run = 0;
            }
            continue;
        }
        if (!in_run) {
            if (used + 1 > cap) {
                *why = 2;
                return 0;
            }
            run_hdr = used++;
            out[run_hdr] = w << 16;
            run_n = 0;
            in_run = 1;
        }
        if (used + 2 > cap || run_n == 0xFFFFu) {
            *why = 2;
            return 0;
        }
        memcpy(&out[used], mb, 4);
        memcpy(&out[used + 1], vb, 4);
        used += 2;
        run_n++;
    }
    if (in_run) {
        out[run_hdr] |= run_n;
    }
    return used;
}

/* Applies a delta to the state words st: 1 when any word changed. */
static inline uint32_t gxrd_apply(uint32_t* st, const uint32_t* d, uint32_t nw) {
    const uint32_t* e = d + nw;
    uint32_t ch = 0;
    while (d < e) {
        uint32_t h = *d++;
        uint32_t* p = st + (h >> 16);
        for (uint32_t c = h & 0xFFFFu; c != 0; c--, p++, d += 2) {
            uint32_t o = *p, n = (o & ~d[0]) | d[1];
            if (n != o) {
                *p = n;
                ch = 1;
            }
        }
    }
    return ch;
}

/* gxrd_apply, calling mark(word index) for each word that changed (gxsplit's chunk marks). */
static inline uint32_t gxrd_apply_m(uint32_t* st, const uint32_t* d, uint32_t nw, void (*mark)(uint32_t)) {
    const uint32_t* e = d + nw;
    uint32_t ch = 0;
    while (d < e) {
        uint32_t h = *d++;
        uint32_t* p = st + (h >> 16);
        for (uint32_t c = h & 0xFFFFu; c != 0; c--, p++, d += 2) {
            uint32_t o = *p, n = (o & ~d[0]) | d[1];
            if (n != o) {
                *p = n;
                mark((uint32_t)(p - st));
                ch = 1;
            }
        }
    }
    return ch;
}

/* The bytes the delta writes (for the verify's compare): sets mark[i] = 1 for each. */
static inline void gxrd_mark(const uint32_t* d, uint32_t nw, uint8_t* mark) {
    const uint32_t* e = d + nw;
    while (d < e) {
        uint32_t h = *d++;
        uint32_t w = h >> 16;
        for (uint32_t c = h & 0xFFFFu; c != 0; c--, w++, d += 2) {
            uint8_t mb[4];
            memcpy(mb, &d[0], 4);
            for (uint32_t k = 0; k < 4; k++) {
                mark[w * 4 + k] |= mb[k] != 0;
            }
        }
    }
}

/* 1 when the delta writes any byte i with sel[i] != 0 (sel: one byte per state byte). */
static inline uint32_t gxrd_touches(const uint32_t* d, uint32_t nw, const uint8_t* sel) {
    const uint32_t* e = d + nw;
    while (d < e) {
        uint32_t h = *d++;
        uint32_t w = h >> 16;
        for (uint32_t c = h & 0xFFFFu; c != 0; c--, w++, d += 2) {
            uint8_t mb[4];
            memcpy(mb, &d[0], 4);
            for (uint32_t k = 0; k < 4; k++) {
                if (mb[k] != 0 && sel[w * 4 + k] != 0) {
                    return 1;
                }
            }
        }
    }
    return 0;
}

#endif
