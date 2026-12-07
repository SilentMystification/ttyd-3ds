// Hit (collision) driver: builds the collision objects from the map joints and answers the ray and
// sphere checks against them.
#include "driver/hitdrv.h"
#include "addr_word.h"
#include "hwaccess.h"
#include <dolphin/os/OSFastCast.h>
#include "dolphin/os.h"
#include "driver/mapdrv.h"
#include "memory.h"
#include "party.h"
#include "version.h"
#include <string.h>

// A u16 in a map file's packed display list: the vertex count after the primitive opcode, or a position index. The
// lists stay in the GameCube's byte order on ports (the GX layer reads them so), so collision reads them big-endian.
#ifdef TARGET_PORT
#include "port3ds/gamepar.h"
#define PGT(f) do { if (port_gt_on > 0) port_gt_acc.f++; } while (0)
#define PGTN(f, n) do { if (port_gt_on > 0) port_gt_acc.f += (u32)(n); } while (0)
#define HIT_DL_U16(p) ((u16)(((const u8*)(p))[0] << 8 | ((const u8*)(p))[1]))
#else
#define HIT_DL_U16(p) (*(u16*)(p))
#define PGT(f)
#define PGTN(f, n)
#endif


#ifdef TARGET_PORT
#include "plat/plat.h"
#include <stdlib.h>
#include <math.h>
#include <malloc.h>
#define HF_ABS(v) ((v) < 0.0f ? -(v) : (v))
/* Switch hitfast (default 0; 1 = fast paths, 2 = verify: both paths on every ray, the original's answer is used and
   the differences are counted). Read once. */
static s32 s_hitfast = -1;
static u32 s_hf_calls, s_hf_differ;
static s32 hitfastMode(void) {
    if (s_hitfast < 0) {
        s32 m = plat_switch_int("hitfast", plat_path_sp());
        s_hitfast = (m < 0 || m > 2) ? 0 : m;
        if (s_hitfast != 0) {
            PLOG_I("hitfast=%d: collision rays skip entries and triangles that cannot be hit%s", (int)s_hitfast,
                   s_hitfast == 2 ? " (verify: both paths run, differences counted)" : "");
        }
    }
    return s_hitfast;
}

#ifdef TARGET_PORT
/* devupdate `set hitfast=0/1` (port3ds/game/test_live.c), at a frame boundary on the game thread. The entry walk tests
   `boxes != NULL`, so a live 1 gives the sphere reject at once and the triangle boxes for maps loaded afterwards (boxes
   are built in hitCalcVtxPosition, freed in hitReInit). */
void hitfastSetLive(s32 m);
void hitfastSetLive(s32 m) {
    s_hitfast = m != 0;
    PLOG_I("hitfast=%d (live)", (int)s_hitfast);
}
#endif

#define HF_E 0.05f /* slack on every box test: float error of the exact tests is below 1e-3, see hf_miss_* */

/* The box of one triangle (world space): centre and half extent of its three vertices (half extent grown by HF_E),
   and its normal quantised to 1/127. */
static void hitBoxSet(HitBox* b, const HitVector* v) {
    const f32* p0 = &v->v0.x;
    const f32* p1 = &v->v1.x;
    const f32* p2 = &v->v2.x;
    f32 sum = 0.0f;
    f32 len2;
    s32 k;
    for (k = 0; k < 3; k++) {
        f32 a = p0[k], c = p1[k], d = p2[k];
        f32 lo = a < c ? a : c;
        f32 hi = a < c ? c : a;
        lo = lo < d ? lo : d;
        hi = hi > d ? hi : d;
        b->c[k] = 0.5f * (lo + hi);
        b->e[k] = 0.5f * (hi - lo) + HF_E;
        sum += a + c + d;
    }
    b->nq[0] = b->nq[1] = b->nq[2] = 0;
    len2 = v->normal.x * v->normal.x + v->normal.y * v->normal.y + v->normal.z * v->normal.z;
    if (len2 > 0.0f && len2 - len2 == 0.0f && sum - sum == 0.0f) {
        f32 inv = 127.0f / sqrtf(len2);
        f32 qx = v->normal.x * inv, qy = v->normal.y * inv, qz = v->normal.z * inv;
        b->nq[0] = (s8)(qx + (qx < 0.0f ? -0.5f : 0.5f));
        b->nq[1] = (s8)(qy + (qy < 0.0f ? -0.5f : 0.5f));
        b->nq[2] = (s8)(qz + (qz < 0.0f ? -0.5f : 0.5f));
    } else {
        b->e[0] = b->e[1] = b->e[2] = 1.0e30f; /* not finite: never rejected */
    }
}

static HitBox* hitBoxAlloc(s32 numVectors) {
    if (hitfastMode() == 0 || numVectors <= 0) {
        return NULL;
    }
    return (HitBox*)memalign(32, (size_t)numVectors * sizeof(HitBox));
}

/* Sphere test of the entry walk, squared and with 0.1 % slack: true only when the original's
   PSVECDistance(endPos, centerWorld) > reach + radius is certainly true (it then also holds with the square root). */
static inline BOOL hf_sph_out(const Vec* e, const HitEntry* en, f32 reach) {
    f32 r = reach + en->radius;
    f32 dx = e->x - en->centerWorld.x;
    f32 dy = e->y - en->centerWorld.y;
    f32 dz = e->z - en->centerWorld.z;
    return r >= 0.0f && dx * dx + dy * dy + dz * dz > r * r * 1.001f;
}

/* Straight-down and straight-up rays (tempfunc, tempfunc2): the exact test accepts only a point (x, z) inside the
   triangle's XZ shadow, at a hit height inside [ylo, yhi]. Used only for triangles whose normal is at least 0.09 off
   the horizontal, where the plane height error stays under 0.02 (and the XZ edge test is not degenerate). */
static inline BOOL hf_miss_ud(const HitBox* b, const Vec* p, f32 ylo, f32 yhi) {
    if (b->nq[1] < 13 && b->nq[1] > -13) {
        return FALSE;
    }
    if (HF_ABS(p->x - b->c[0]) > b->e[0] || HF_ABS(p->z - b->c[2]) > b->e[2]) {
        return TRUE;
    }
    return b->c[1] + b->e[1] + 0.05f < ylo || b->c[1] - b->e[1] - 0.05f > yhi;
}

typedef struct HfRay {
    Vec m;   /* segment midpoint (endPos) */
    Vec hs;  /* half the segment: dir * reach */
    Vec ha;  /* |hs| */
    s32 di[3]; /* dir scaled to at most 4096 in its largest component */
    s32 thr;   /* guard: |nq . di| must be at least this (sin of the angle between ray and plane >= 0.03) */
} HfRay;

/* Horizontal and general rays (checkTriVec_xz, tempfunc3): the exact test accepts only a hit point on the segment
   inside the triangle. Separating-axis test of the segment against the triangle's box (grown by HF_E; the cross
   axes' float error is below 3e-3 of |h| for map coordinates under 1e4, the margin is 5e-2 of it). A reject stands
   only for rays that are not nearly parallel to the plane (there the hit point moves a lot for a small float
   error); the guard runs only for a rejected triangle, in integers. */
static inline BOOL hf_miss_gen(const HitBox* b, const HfRay* r) {
    f32 mx = r->m.x - b->c[0];
    f32 my = r->m.y - b->c[1];
    f32 mz = r->m.z - b->c[2];
    f32 ex = b->e[0], ey = b->e[1], ez = b->e[2];
    s32 dq;
    if (!(HF_ABS(my) > ey + r->ha.y || HF_ABS(mx) > ex + r->ha.x || HF_ABS(mz) > ez + r->ha.z ||
          HF_ABS(my * r->hs.z - mz * r->hs.y) > ey * r->ha.z + ez * r->ha.y ||
          HF_ABS(mz * r->hs.x - mx * r->hs.z) > ez * r->ha.x + ex * r->ha.z ||
          HF_ABS(mx * r->hs.y - my * r->hs.x) > ex * r->ha.y + ey * r->ha.x)) {
        return FALSE;
    }
    dq = b->nq[0] * r->di[0] + b->nq[1] * r->di[1] + b->nq[2] * r->di[2];
    return (dq < 0 ? -dq : dq) >= r->thr;
}

/* Horizontal rays (dir.y == 0, checkTriVec_xz): the hit point has the ray's height, and the exact test accepts a
   point only inside the triangle projected along the ray, whose height range is the triangle's. For floor-like and
   ceiling-like triangles (normal at least 0.09 off the horizontal, so the ray is not edge-on to them) that rejects
   with one compare, without the guard. */
static inline BOOL hf_miss_xz(const HitBox* b, const HfRay* r) {
    if ((b->nq[1] >= 13 || b->nq[1] <= -13) && HF_ABS(r->m.y - b->c[1]) > b->e[1]) {
        return TRUE;
    }
    return hf_miss_gen(b, r);
}

/* Flat sphere array of the active hit list. The ray checks walk the active list through nextActive and read each entry's sphere (centreWorld, radius at
   0xC0 and 0xCC, nextActive at 0xE0: two cache lines an entry, one dependent miss after the other). hitPreCheck (hitMain, once a
   frame, and hitDelete) records the list in order in s_dc.ptr; the sphere of each entry goes into s_dc.bnd (16 bytes, two entries
   a cache line), refreshed from the pointer array (with prefetch) at the first ray after a matrix or radius change. A ray scans
   bnd with the squared hf_sph_out test and visits, in the same order, only the entries it passes: the entries the walk would
   hand to the filter and the exact sphere test (the filters are pure). mario_hit.c (Mario's wall bursts) relinks nextActive;
   the arrays keep the full list, which gives the same answers (the burst's culled list loses no entry a ray can hit). */
static struct {
    HitEntry** ptr;
    f32* bnd; /* cx, cy, cz, radius per entry */
    s32 n, cap;
    BOOL valid, dirty;
} s_dc;

static inline void hdcDirty(void) {
    s_dc.dirty = TRUE;
}

static inline void hdcBegin(void) {
    s_dc.n = 0;
    s_dc.valid = FALSE;
    s_dc.dirty = TRUE;
}

static void hdcAdd(HitEntry* hit) {
    if (s_dc.n >= s_dc.cap) {
        s32 cap = s_dc.cap ? s_dc.cap * 2 : 512;
        HitEntry** np = (HitEntry**)realloc(s_dc.ptr, (size_t)cap * sizeof(HitEntry*));
        f32* nb;
        if (np == NULL) {
            return;
        }
        s_dc.ptr = np;
        nb = (f32*)realloc(s_dc.bnd, (size_t)cap * 4 * sizeof(f32));
        if (nb == NULL) {
            return;
        }
        s_dc.bnd = nb;
        s_dc.cap = cap;
    }
    s_dc.ptr[s_dc.n++] = hit;
}

static inline void hdcEnd(s32 total) {
    s_dc.valid = s_dc.n == total && total > 0;
}

static void hdcRefresh(void) {
    s32 i;
    s32 n = s_dc.n;
    for (i = 0; i < n; i++) {
        const HitEntry* e = s_dc.ptr[i];
        f32* b = &s_dc.bnd[4 * i];
        if (i + 4 < n) {
            __builtin_prefetch((const u8*)s_dc.ptr[i + 4] + 0xC0);
        }
        b[0] = e->centerWorld.x;
        b[1] = e->centerWorld.y;
        b[2] = e->centerWorld.z;
        b[3] = e->radius;
    }
    s_dc.dirty = FALSE;
}

/* The next entry after index *pi the sphere test (hf_sph_out) does not reject, or NULL. */
static inline HitEntry* hdcNext(s32* pi, const Vec* e, f32 reach) {
    s32 i = *pi + 1;
    s32 n = s_dc.n;
    const f32* b = s_dc.bnd + 4 * i;
    for (; i < n; i++, b += 4) {
        f32 r = reach + b[3];
        f32 dx = e->x - b[0];
        f32 dy = e->y - b[1];
        f32 dz = e->z - b[2];
        __builtin_prefetch(b + 16);
        if (!(r >= 0.0f && dx * dx + dy * dy + dz * dz > r * r * 1.001f)) {
            *pi = i;
            return s_dc.ptr[i];
        }
    }
    *pi = n;
    return NULL;
}
#endif


#ifdef TARGET_PORT
/* Entry-level reject for the collision rays of hitfast (the former switch hitent, plain code since 2026-12-07).
   A horizontal or straight-down/up ray of hitfast tests each triangle's box. Here the boxes of one entry are summed
   at build time in two classes (HitSum): F = floor-like (|nq y| >= 13), O = the rest. For one ray a whole class is skipped
   when the per-triangle test of hitfast would reject every triangle of it:
   - straight-down/up ray (hf_miss_ud): every F triangle is rejected when the point lies outside the union box in x or z, or the
     height range [ylo, yhi] misses the union's. The O triangles are never rejected there (only the exact test), so they stay.
   - horizontal ray (hf_miss_xz): every F triangle is rejected when the ray height is outside the union's height. Every O
     triangle is rejected (hf_miss_gen: separating axes against its box, plus the guard that the ray is not nearly parallel to the
     plane) when the same separating-axis test on the union box separates the segment (each box is inside the union, so each is
     separated as well) and the guard holds for every distinct (nq x, nq z) of the class (dir y = 0, so only those enter the dot).
   The skipped triangles are those hitfast would skip, so the answer equals hitfast's. Every union test has 0.01 slack (float
   error of the tests is below 0.002 for coordinates under 1e4). The index lists keep the triangle order. */
#define HE_SLACK 0.01f

static HitSum* hitSumAlloc(s32 numVectors) {
    HitSum* h;
    if (hitfastMode() == 0 || numVectors <= 0) {
        return NULL;
    }
    h = (HitSum*)malloc(sizeof(HitSum) + (size_t)numVectors * sizeof(u32));
    if (h != NULL) {
        h->fl = (u32*)(h + 1);
        h->ol = h->fl;
        h->nf = h->no = 0;
    }
    return h;
}

static void hitSumBuild(HitSum* h, const HitBox* b, s32 n) {
    s32 i, k;
    s32 nf = 0, no = 0;
    u32* lst = (u32*)(h + 1);
    int fbad = 0, obad = 0;
    for (k = 0; k < 3; k++) {
        h->flo[k] = h->olo[k] = 1.0e30f;
        h->fhi[k] = h->ohi[k] = -1.0e30f;
    }
    h->ngp = 0;
    /* count the classes first: the F list is lst[0..nf), the O list lst[nf..nf+no) */
    for (i = 0; i < n; i++) {
        if (b[i].nq[1] >= 13 || b[i].nq[1] <= -13) {
            nf++;
        }
    }
    h->fl = lst;
    h->ol = lst + nf;
    h->nf = (u32)nf;
    h->no = (u32)(n - nf);
    nf = 0;
    for (i = 0; i < n; i++) {
        const HitBox* x = &b[i];
        int isF = x->nq[1] >= 13 || x->nq[1] <= -13;
        f32* lo = isF ? h->flo : h->olo;
        f32* hi = isF ? h->fhi : h->ohi;
        int* bad = isF ? &fbad : &obad;
        for (k = 0; k < 3; k++) {
            f32 l = x->c[k] - x->e[k], u = x->c[k] + x->e[k];
            if (!(l - l == 0.0f) || !(u - u == 0.0f)) {
                *bad = 1;
                continue;
            }
            lo[k] = l < lo[k] ? l : lo[k];
            hi[k] = u > hi[k] ? u : hi[k];
        }
        if (isF) {
            h->fl[nf++] = (u32)i;
        } else {
            h->ol[no++] = (u32)i;
            if (h->ngp >= 0) {
                s32 g;
                for (g = 0; g < h->ngp; g++) {
                    if (h->gp[g][0] == x->nq[0] && h->gp[g][1] == x->nq[2]) {
                        break;
                    }
                }
                if (g == h->ngp) {
                    if (h->ngp < 8) {
                        h->gp[h->ngp][0] = x->nq[0];
                        h->gp[h->ngp][1] = x->nq[2];
                        h->ngp++;
                    } else {
                        h->ngp = -1;
                    }
                }
            }
        }
    }
    if (fbad) { /* a box that is not finite: the class is never skipped */
        for (k = 0; k < 3; k++) {
            h->flo[k] = -1.0e30f;
            h->fhi[k] = 1.0e30f;
        }
    }
    if (obad) {
        for (k = 0; k < 3; k++) {
            h->olo[k] = -1.0e30f;
            h->ohi[k] = 1.0e30f;
        }
    }
}
#endif


#ifdef TARGET_PORT
/* The separating-axis test of hf_miss_gen against a box (centre c, half extent e), without the guard. */
static inline BOOL hf_sat(const f32* c, const f32* e, const HfRay* r) {
    f32 mx = r->m.x - c[0];
    f32 my = r->m.y - c[1];
    f32 mz = r->m.z - c[2];
    return HF_ABS(my) > e[1] + r->ha.y || HF_ABS(mx) > e[0] + r->ha.x || HF_ABS(mz) > e[2] + r->ha.z ||
           HF_ABS(my * r->hs.z - mz * r->hs.y) > e[1] * r->ha.z + e[2] * r->ha.y ||
           HF_ABS(mz * r->hs.x - mx * r->hs.z) > e[2] * r->ha.x + e[0] * r->ha.z ||
           HF_ABS(mx * r->hs.y - my * r->hs.x) > e[0] * r->ha.y + e[1] * r->ha.x;
}

/* Which classes of the entry a horizontal ray (dir y == 0) skips: bit 0 = F, bit 1 = O. */
static inline u32 he_skip_xz(const HitSum* h, const HfRay* r) {
    u32 m = 0;
    if (h->nf == 0 || r->m.y < h->flo[1] - HE_SLACK || r->m.y > h->fhi[1] + HE_SLACK) {
        m |= 1;
    }
    if (h->no == 0) {
        m |= 2;
    } else if (h->ngp >= 0) {
        f32 c[3], e[3];
        s32 g, k;
        for (k = 0; k < 3; k++) {
            c[k] = 0.5f * (h->olo[k] + h->ohi[k]);
            e[k] = 0.5f * (h->ohi[k] - h->olo[k]) + HE_SLACK;
        }
        if (hf_sat(c, e, r)) {
            for (g = 0; g < h->ngp; g++) {
                s32 dq = h->gp[g][0] * r->di[0] + h->gp[g][1] * r->di[2];
                if ((dq < 0 ? -dq : dq) < r->thr) {
                    break;
                }
            }
            if (g == h->ngp) {
                m |= 2;
            }
        }
    }
    return m;
}

/* The F class of the entry for a straight-down/up ray at p with the height range [ylo, yhi]: 1 = skipped. */
static inline u32 he_skip_ud(const HitSum* h, const Vec* p, f32 ylo, f32 yhi) {
    if (h->nf == 0 || p->x < h->flo[0] - HE_SLACK || p->x > h->fhi[0] + HE_SLACK || p->z < h->flo[2] - HE_SLACK ||
        p->z > h->fhi[2] + HE_SLACK || h->fhi[1] + 0.05f + HE_SLACK < ylo || h->flo[1] - 0.05f - HE_SLACK > yhi) {
        return 1;
    }
    return 0;
}
#endif

// prototypes for asm stopgap forward references
static void hitDamageReturnSet(HitEntry* hit, HitDamageReturn* damage, BOOL recursion);
static void hitObjGetPosSub(HitEntry* hit, Vec* position, s32* counter, BOOL recursion);
static BOOL chkFilterAttr(HitCheckQuery* query, HitEntry* entry);
static BOOL checkTriVec_xz(HitCheckQuery* query, HitVector* vector);
static s32 hitCalcVtxPosition(HitEntry* hit);
static void hitReCalcMatrix2(HitEntry* hit, Mtx mtx, BOOL recursion);
static void hitAtrOff(HitEntry* hit, u32 mask, s32 r);
static void hitAtrOn(HitEntry* hit, u32 mask, s32 r);
static void hitFlgOff(HitEntry* hit, u16 mask, s32 r);
static void hitFlgOn(HitEntry* hit, u16 mask, s32 r);
static HitEntry* hitEntrySub(MapFileJoint* joint, HitEntry* parent, Mtx parentMtx, BOOL ignoreSiblings, s32 mapIndex);
static HitEntry* _hitEnt(MapFileJoint* joint, HitEntry* parent, Mtx parentMtx, s32 mapIndex);

/*
    00012b2c 000004 8001810c  4 hitInit 	hitdrv.o
    00012a94 000098 80018074  4 hitReInit 	hitdrv.o
    0001260c 000488 80017bec  4 _hitEnt 	hitdrv.o
    00012394 000278 80017974  4 hitEntrySub 	hitdrv.o
    000122fc 000098 800178dc  4 hitEntry 	hitdrv.o
    0001228c 000070 8001786c  4 hitEntryMOBJ 	hitdrv.o
    000121e8 0000a4 800177c8  4 hitDelete 	hitdrv.o
    00011fc4 000224 800175a4  4 hitMain 	hitdrv.o
    00011ef0 0000d4 800174d0  4 hitObjFlagOn 	hitdrv.o
    00011e1c 0000d4 800173fc  4 hitObjFlagOff 	hitdrv.o
    00011b0c 000310 800170ec  4 hitFlgOn 	hitdrv.o
    000117f4 000318 80016dd4  4 hitFlgOff 	hitdrv.o
    0001171c 0000d8 80016cfc  4 hitGrpFlagOn 	hitdrv.o
    00011644 0000d8 80016c24  4 hitGrpFlagOff 	hitdrv.o
    00011570 0000d4 80016b50  4 hitObjAttrOn 	hitdrv.o
    0001149c 0000d4 80016a7c  4 hitObjAttrOff 	hitdrv.o
    0001118c 000310 8001676c  4 hitAtrOn 	hitdrv.o
    00010e78 000314 80016458  4 hitAtrOff 	hitdrv.o
    00010da0 0000d8 80016380  4 hitGrpAttrOn 	hitdrv.o
    00010cc8 0000d8 800162a8  4 hitGrpAttrOff 	hitdrv.o
    00010c68 000060 80016248  4 hitReCalcMatrix 	hitdrv.o
    000107bc 0004ac 80015d9c  4 hitReCalcMatrix2 	hitdrv.o
    00010308 0004b4 800158e8  4 hitCalcVtxPosition 	hitdrv.o
    0000f878 000a90 80014e58  4 hitCheckVecFilter 	hitdrv.o
    0000f750 000128 80014d30  4 hitCheckFilter 	hitdrv.o
    0000f3a4 0003ac 80014984  4 checkTriVec_xz 	hitdrv.o
    0000f2c0 0000e4 800148a0  4 hitCheckVecHitObjXZ 	hitdrv.o
    0000f2a8 000018 80014888  4 chkFilterAttr 	hitdrv.o
    0000f174 000134 80014754  4 hitCheckAttr 	hitdrv.o
    UNUSED   00002c ........ chkFilterAttr2 hitdrv.o
    UNUSED   000138 ........ hitCheckAttrOnly hitdrv.o
    0000ec18 00055c 800141f8  4 hitCheckSphereFilter 	hitdrv.o
    UNUSED   000088 ........ hitPreCheck hitdrv.o
    0000eb68 0000b0 80014148  4 hitNameToPtr 	hitdrv.o
    0000e5fc 00056c 80013bdc  4 hitObjGetPosSub 	hitdrv.o
    0000e4ac 000150 80013a8c  4 hitObjGetPos 	hitdrv.o
    0000e3d4 0000d8 800139b4  4 hitObjGetNormal 	hitdrv.o
    0000e3b8 00001c 80013998  4 hitGetName 	hitdrv.o
    0000e3a0 000018 80013980  4 hitGetAttr 	hitdrv.o
    0000e054 00034c 80013634  4 hitDamageReturnSet 	hitdrv.o
    0000df8c 0000c8 8001356c  4 hitGrpDamageReturnSet 	hitdrv.o
    0000df80 00000c 80013560  4 hitGetDamageReturnPos 	hitdrv.o
    0000de88 0000f8 80013468  4 hitBindMapObj 	hitdrv.o
    0000dd7c 00010c 8001335c  4 hitBindUpdate 	hitdrv.o
    UNUSED   0006a4 ........ dbg_hitObjDisp hitdrv.o
    UNUSED   00022c ........ bounding_sphere hitdrv.o
    UNUSED   000528 ........ bounding_box hitdrv.o
    UNUSED   000038 ........ hitGetEntNum hitdrv.o
    UNUSED   00004c ........ hitNumberToPtr hitdrv.o
    0000dd7c 005e1c 8001335c  1 .text 	hitdrv.o
*/

#if VERSION >= VERSION_JP
HitEntry* hitActiveListTop; // head of the active hit list (linked through nextActive)
#endif

// local prototypes
static void hitReCalcMatrix2(HitEntry* hit, Mtx mtx, BOOL recursion);
static s32 hitCalcVtxPosition(HitEntry* hit);

inline BOOL tempfunc(HitCheckQuery* query, HitVector* vector);
inline BOOL tempfunc2(HitCheckQuery* query, HitVector* vector);
inline BOOL tempfunc3(HitCheckQuery* query, HitVector* vector);
static BOOL checkTriVec_xz(HitCheckQuery* query, HitVector* vector);
static BOOL chkFilterAttr(HitCheckQuery* query, HitEntry* entry);
static void hitObjGetPosSub(HitEntry* hit, Vec* position, s32* counter, BOOL recursion);
static void hitDamageReturnSet(HitEntry* hit, HitDamageReturn* damage, BOOL recursion);

/** Boot setup for the collision driver; empty, all state lives with the loaded maps. */
void hitInit(void) {
    ; // stubbed in retail
}

/** Frees the collision objects and their triangle lists of every loaded map, e.g. before a map change. */
void hitReInit(void) {
    MapEntry* entry;
    MapWork* wp;
    s32 j;
    s32 i;
    HitEntry* hit;

    wp = mapGetWork();
    entry = wp->entries;
    for (i = 0; i < wp->entries->count; entry++, i++) {
        hit = entry->hitEntries;
        if (hit != NULL) {
            for (j = 0; j < entry->hitNumJoints; j++, hit++) {
                if (hit->vectors != NULL) {
                    _mapFree(hit->vectors);
                }
#ifdef TARGET_PORT
                free(hit->boxes);
                hit->boxes = NULL;
                free(hit->sum);
                hit->sum = NULL;
#endif
            }
            _mapFree(entry->hitEntries);
            entry->hitEntries = NULL;
            entry->hitNumJoints = 0;
        }
    }
#ifdef TARGET_PORT
    s_dc.valid = FALSE;
    s_dc.n = 0;
    portNameIdxChanged();
#endif
}

/** This function is cursed, managed to hit 99% - https://decomp.me/scratch/FjwSA */
static HitEntry* _hitEnt(MapFileJoint* joint, HitEntry* parent, Mtx parentMtx, s32 mapIndex) {
    MapWork* wp = mapGetWork();
    HitEntry* hit = wp->entries[mapIndex].hitEntries;
    Mtx trans, scale, rotX, rotY, rotZ;
    Vec vtmp;
    s32 i;

    for (i = 0; i < wp->entries[mapIndex].hitNumJoints; hit++, i++) {
        if (!hit->joint) {
            break;
        }
    }

    hit->flags = 0;
    hit->joint = joint;
    hit->mapIndex = mapIndex;

    MTXTrans(trans, joint->translation.x, joint->translation.y, joint->translation.z);
    MTXScale(scale, joint->scale.x, joint->scale.y, joint->scale.z);
    MTXRotRad(rotX, 'x', MTXDegToRad(joint->rotation.x));
    MTXRotRad(rotY, 'y', MTXDegToRad(joint->rotation.y));
    MTXRotRad(rotZ, 'z', MTXDegToRad(joint->rotation.z));
    MTXConcat(trans, rotZ, trans);
    MTXConcat(trans, rotY, trans);
    MTXConcat(trans, rotX, trans);
    MTXConcat(trans, scale, hit->localMtx);
    MTXConcat(parentMtx, hit->localMtx, hit->worldMtx);

    hit->parent = parent;
    hit->sibling = NULL;
    hit->child = NULL;
    hit->vectors = NULL;
#ifdef TARGET_PORT
    hit->boxes = NULL;
    hit->sum = NULL;
#endif

    if (joint->drawMode != NULL) {
        hit->attributes = joint->drawMode->hitAttributes;
    } else {
        hit->attributes = 0;
    }

    if (joint->partCount) {
        VECAdd(&joint->bboxMin, &joint->bboxMax, &hit->centerLocal);
        VECScale(&hit->centerLocal, &hit->centerLocal, 0.5f);
    } else {
        hit->centerLocal = joint->translation;
    }
    MTXMultVec(hit->worldMtx, &hit->centerLocal, &hit->centerWorld);

    joint->bboxMin.x -= 0.1f;
    joint->bboxMin.y -= 0.1f;
    joint->bboxMin.z -= 0.1f;
    joint->bboxMax.x += 0.1f;
    joint->bboxMax.y += 0.1f;
    joint->bboxMax.z += 0.1f;

    MTXMultVec(hit->worldMtx, &hit->joint->bboxMax, &vtmp);
    hit->radius = PSVECDistance(&vtmp, &hit->centerWorld);
#ifdef TARGET_PORT
    hdcDirty();
#endif

    {
        s32 numVectors, j;
        s32 partIdx;
        for (numVectors = 0, partIdx = 0; partIdx < hit->joint->partCount; partIdx++) {
            MapFileMesh* mesh = hit->joint->parts[partIdx].mesh;
            if (mesh == NULL) {
                continue;
            }

            if (!mesh->isPackedDisplay) {
                for (j = 0; j < mesh->displayListCount; j++) {
                    numVectors += mesh->displayLists.normalLists[j]->count - 2;
                }
            } else {
                // FAKE: i (dead after the joint search) as the packed counter and j holding the list offset: their later webs become the @ temps that give the target colouring
                for (i = 0; i < mesh->displayListCount; i++) {
                    j = mesh->displayLists.packedLists[i].offset;
                    numVectors += HIT_DL_U16((AddrWord)j + 1) - 2;
                }
            }
        }

        if (numVectors > 0) {
            hit->vectors = _mapAlloc(sizeof(HitVector) * numVectors);
#ifdef TARGET_PORT
            hit->boxes = hitBoxAlloc(numVectors);
            hit->sum = hit->boxes != NULL ? hitSumAlloc(numVectors) : NULL;
#endif
            hit->vectorCount = hitCalcVtxPosition(hit);
        }
    }
    return hit;
}

/**
 * Builds collision objects for joint and its children (and, unless ignoreSiblings,
 * its following siblings) below parent, recursively; returns the object for joint.
 */
static HitEntry* hitEntrySub(MapFileJoint* joint, HitEntry* parent, Mtx parentMtx, BOOL ignoreSiblings, s32 mapIndex) {
    HitEntry* entry = _hitEnt(joint, parent, parentMtx, mapIndex);
    if (joint->child != NULL) {
        entry->child = hitEntrySub(joint->child, entry, entry->worldMtx, FALSE, mapIndex);
    }
    if (!ignoreSiblings && joint->next != NULL) {
        entry->sibling = hitEntrySub(joint->next, parent, parentMtx, FALSE, mapIndex);
    }
    return entry;
}

/**
 * Builds the collision objects for a whole map model from its root joint,
 * allocating room for its joints plus 128 spare objects (used by the map objects added later).
 * Called by the map driver when map mapIndex loads.
 */
HitEntry* hitEntry(MapFileJoint* root, Mtx rootMtx, s32 mapIndex) {
    MapWork* wp = mapGetWork();
    u32 size;

    wp->entries[mapIndex].hitNumJoints = mapGetJoints(root);
    size = OSRoundUp32B(((wp->entries[mapIndex].hitNumJoints + 128) * sizeof(HitEntry)));
    wp->entries[mapIndex].hitEntries = _mapAlloc(size);
    memset(wp->entries[mapIndex].hitEntries, 0, size);
    return hitEntrySub(root, NULL, rootMtx, TRUE, mapIndex);
}

/**
 * Adds collision objects for a map object's model (a block, switch or other mobj) to map 0,
 * using the spare room hitEntry reserved.
 */
HitEntry* hitEntryMOBJ(MapFileJoint* joint, Mtx mtx) {
    MapWork* wp = mapGetWork();

    wp->entries[0].hitNumJoints += mapGetJoints(joint);
#ifdef TARGET_PORT
    {
        HitEntry* hit = hitEntrySub(joint, NULL, mtx, TRUE, 0);
        portNameIdxChanged(); // new names in the hit list
        return hit;
    }
#else
    return hitEntrySub(joint, NULL, mtx, TRUE, 0);
#endif
}

typedef struct HitAnimJointList {
    s32 count;
    void* joints[1];
} HitAnimJointList;

/**
 * Builds the list of hit objects the checks walk (hitActiveListTop).
 * The demo has no active list: hit objects without parts are flagged 0x8000 and skipped by the checks.
 */
inline void hitPreCheck(void) {
    MapEntry* entry;
    s32 i;
    s32 j;
    MapWork* wp = mapGetWork();
    HitEntry* hit;
#if VERSION >= VERSION_JP
    HitEntry* prev;
#ifdef TARGET_PORT
    s32 total = 0;
#endif

    prev = hitActiveListTop = NULL;
#ifdef TARGET_PORT
    hdcBegin();
#endif
#endif
    i = 0;
    entry = wp->entries;
    for (; i < wp->entries->count; entry++, i++) {
        hit = entry->hitEntries;
        for (j = 0; j < entry->hitNumJoints; j++, hit++) {
#if VERSION <= VERSION_DEMO_JP
            hit->flags |= HIT_FLAG_NO_GEOMETRY;
            if (hit->joint->partCount != 0) {
                hit->flags &= ~HIT_FLAG_NO_GEOMETRY;
            }
#else
            if (hit->joint->partCount != 0 && !(hit->flags & (HIT_FLAG_OFF | HIT_FLAG_DELETED))) {
                if (prev == NULL) {
                    hitActiveListTop = hit;
                    prev = hit;
                } else {
                    prev->nextActive = hit;
                    prev = hit;
                }
#ifdef TARGET_PORT
                hdcAdd(hit);
                total++;
#endif
            }
#endif
        }
    }
#if VERSION >= VERSION_JP
    if (prev != NULL) {
        prev->nextActive = NULL;
    }
#ifdef TARGET_PORT
    hdcEnd(total);
#endif
#endif
}
/** hitNameToPtr without its NULL check: the first live collision object named name in any loaded map, or NULL. */
inline HitEntry* hitNameToPtrNoChk(const char* name) {
    MapWork* wp = mapGetWork();
    MapEntry* map;
    HitEntry* hit;
    s32 i, j;

#ifdef TARGET_PORT
    if (port_nameidx_on()) { // mapnameidx (or gamecnt's probe counts): port3ds/game/nameidx.c
        return portHitNameToPtr(wp, name, __builtin_return_address(0));
    }
#endif
    map = wp->entries;
    for (i = 0; i < wp->entries->count; map++, i++) {
        hit = map->hitEntries;
        for (j = 0; j < map->hitNumJoints; j++, hit++) {
            if (!(hit->flags & HIT_FLAG_DELETED) && !strcmp(hit->joint->name, name)) {
                return hit;
            }
        }
    }
    return NULL;
}

/**
 * Removes the collision object named name: it is flagged deleted (0x80) and the checks skip it from then on;
 * the JP and later releases also rebuild the active list.
 */
void hitDelete(const char* name) {
    MapWork* wp = mapGetWork();
    s32 j;
    s32 i;

    for (i = 0; i < wp->entries->count; i++) {
        HitEntry* hit;

        for (j = 0, hit = wp->entries[i].hitEntries; j < wp->entries[i].hitNumJoints; j++, hit++) {
            if (hit->flags & HIT_FLAG_DELETED) {
                continue;
            }
            if (strcmp(name, hit->joint->name) == 0) {
                hit->flags |= HIT_FLAG_DELETED;
#if VERSION >= VERSION_JP
                hitPreCheck();
#endif
                return;
            }
        }
    }
}

/**
 * Once per frame: rebuilds the list of collision objects the checks walk,
 * applies the current frame of every playing map animation to the collision objects it moves,
 * and recomputes the world matrices and triangles of the maps that changed.
 */
void hitMain(void) {
    void** joints;
    MapEntry* entry;
    MapWork* wp = mapGetWork();
    s32 j;
    s32 k;
    s32 i;
    MapEntryAnimData* anim;
    BOOL recalc;
    HitAnimJointList* list;
    HitEntry* hit;
    Mtx mtx;

    hitPreCheck();
    entry = wp->entries;
    for (i = 0; i < wp->entries->count; entry++, i++) {
        anim = entry->animData;
        for (recalc = FALSE, j = 0; j < entry->numAnims; j++, anim++) {
            list = (HitAnimJointList*)anim->anim->jointAnims;
            if (!(anim->flags & MAP_ANIM_FLAG_PLAYING)) {
                continue;
            }
            if ((anim->flags & MAP_ANIM_FLAG_ENDED) && (anim->flags & MAP_ANIM_FLAG_HIT_APPLIED)) {
                continue;
            }
            if (list == NULL) {
                continue;
            }
            joints = (void**)list;
            for (k = 0; k < list->count; joints++, k++) {
                hit = hitNameToPtr(*(const char**)joints[1]);
                if (hit != NULL) {
                    mapCalcAnimMatrix(hit->animMtx, hit->localMtx, anim, joints[1]);
                    recalc = TRUE;
                    hit->flags |= HIT_FLAG_ANIM_MTX;
                    hit->flags |= HIT_FLAG_MTX_DIRTY;
                    anim->flags |= MAP_ANIM_FLAG_HIT_APPLIED;
                }
            }
        }
        if (recalc) {
            PSMTXScale(mtx, 10.0f, 10.0f, 10.0f);
            hitReCalcMatrix2(entry->rootHitObj, mtx, FALSE);
        }
    }
}

static void hitFlgOn(HitEntry* hit, u16 mask, s32 r);
static void hitFlgOff(HitEntry* hit, u16 mask, s32 r);
static void hitAtrOn(HitEntry* hit, u32 mask, s32 r);
static void hitAtrOff(HitEntry* hit, u32 mask, s32 r);

/** Sets flag bits mask on the collision object named name (reports a map error if there is none). */
void hitObjFlagOn(const char* name, u16 mask) {
    HitEntry* hit = hitNameToPtr(name);
    if (hit == NULL) {
        mapErrorEntry(1, name);
        return;
    }
    hit->flags |= mask;
}

/** Clears flag bits mask on the collision object named name. */
void hitObjFlagOff(const char* name, u16 mask) {
    HitEntry* hit = hitNameToPtr(name);
    if (hit == NULL) {
        mapErrorEntry(1, name);
        return;
    }
    hit->flags &= ~mask;
}

/** Sets flag bits mask on hit and all its descendants, and on its following siblings too when r is set. */
static void hitFlgOn(HitEntry* hit, u16 mask, s32 r) {
    hit->flags |= mask;
    if (hit->child != NULL) {
        hitFlgOn(hit->child, mask, 1);
    }
    if (r != 0 && hit->sibling != NULL) {
        hitFlgOn(hit->sibling, mask, 1);
    }
}

/** Clears flag bits mask on hit and all its descendants, and on its following siblings too when r is set. */
static void hitFlgOff(HitEntry* hit, u16 mask, s32 r) {
    hit->flags &= ~mask;
    if (hit->child != NULL) {
        hitFlgOff(hit->child, mask, 1);
    }
    if (r != 0 && hit->sibling != NULL) {
        hitFlgOff(hit->sibling, mask, 1);
    }
}

/**
 * Sets flag bits mask on the collision object named name and everything below it,
 * e.g. to turn off the collision of a whole group.
 */
void hitGrpFlagOn(const char* name, u16 mask) {
    HitEntry* hit = hitNameToPtr(name);
    if (hit == NULL) {
        mapErrorEntry(1, name);
        return;
    }
    hitFlgOn(hit, mask, 0);
}

/** Clears flag bits mask on the collision object named name and everything below it. */
void hitGrpFlagOff(const char* name, u16 mask) {
    HitEntry* hit = hitNameToPtr(name);
    if (hit == NULL) {
        mapErrorEntry(1, name);
        return;
    }
    hitFlgOff(hit, mask, 0);
}

/** Sets attribute bits mask (surface kinds the checks filter on) on the collision object named name. */
void hitObjAttrOn(const char* name, u32 mask) {
    HitEntry* hit = hitNameToPtr(name);
    if (hit == NULL) {
        mapErrorEntry(1, name);
        return;
    }
    hit->attributes |= mask;
}

/** Clears attribute bits mask on the collision object named name. */
void hitObjAttrOff(const char* name, u32 mask) {
    HitEntry* hit = hitNameToPtr(name);
    if (hit == NULL) {
        mapErrorEntry(1, name);
        return;
    }
    hit->attributes &= ~mask;
}

/** Sets attribute bits mask on hit and all its descendants, and on its following siblings too when r is set. */
static void hitAtrOn(HitEntry* hit, u32 mask, s32 r) {
    hit->attributes |= mask;
    if (hit->child != NULL) {
        hitAtrOn(hit->child, mask, 1);
    }
    if (r != 0 && hit->sibling != NULL) {
        hitAtrOn(hit->sibling, mask, 1);
    }
}

/** Clears attribute bits mask on hit and all its descendants, and on its following siblings too when r is set. */
static void hitAtrOff(HitEntry* hit, u32 mask, s32 r) {
    hit->attributes &= ~mask;
    if (hit->child != NULL) {
        hitAtrOff(hit->child, mask, 1);
    }
    if (r != 0 && hit->sibling != NULL) {
        hitAtrOff(hit->sibling, mask, 1);
    }
}

/** Sets attribute bits mask on the collision object named name and everything below it. */
void hitGrpAttrOn(const char* name, u32 mask) {
    HitEntry* hit = hitNameToPtr(name);
    if (hit == NULL) {
        mapErrorEntry(1, name);
        return;
    }
    hitAtrOn(hit, mask, 0);
}

/** Clears attribute bits mask on the collision object named name and everything below it. */
void hitGrpAttrOff(const char* name, u32 mask) {
    HitEntry* hit = hitNameToPtr(name);
    if (hit == NULL) {
        mapErrorEntry(1, name);
        return;
    }
    hitAtrOff(hit, mask, 0);
}

/**
 * Moves collision object hit (and everything below it) to parent matrix mtx:
 * recomputes its world matrix, triangles and bounding radius. Used when a map object or bound joint moves.
 */
void hitReCalcMatrix(HitEntry* hit, Mtx mtx) {
    Vec world;

    hit->flags |= HIT_FLAG_MTX_DIRTY;
    hitReCalcMatrix2(hit, mtx, FALSE);
    MTXMultVec(hit->worldMtx, &hit->joint->bboxMax, &world);
    hit->radius = PSVECDistance(&world, &hit->centerWorld);
#ifdef TARGET_PORT
    hdcDirty();
#endif
}

/**
 * Recomputes world matrices and triangles down the tree from hit for the objects flagged dirty (0x40)
 * and everything below them, applying an animation matrix (0x10) or a bound map object's transform (0x20).
 */
static void hitReCalcMatrix2(HitEntry* hit, Mtx mtx, BOOL recursion) {
    int doCalc;

    doCalc = 0;
    if (hit->flags & HIT_FLAG_MTX_DIRTY) {
        doCalc = 1;
    }
    if (recursion != 0) {
        doCalc = 1;
    }
    if (doCalc != 0) {
        if (hit->flags & HIT_FLAG_ANIM_MTX) {
            PSMTXConcat(mtx, hit->animMtx, hit->worldMtx);
        } else {
            PSMTXConcat(mtx, hit->localMtx, hit->worldMtx);
        }
        if (hit->flags & HIT_FLAG_BOUND) {
            PSMTXConcat(hit->worldMtx, hit->mapObj->transformMtx, hit->worldMtx);
        }
        PSMTXMultVec(hit->worldMtx, &hit->centerLocal, &hit->centerWorld);
#ifdef TARGET_PORT
        hdcDirty();
#endif
        hitCalcVtxPosition(hit);
        hit->flags &= ~HIT_FLAG_MTX_DIRTY;
        if (hit->child != NULL) {
            hitReCalcMatrix2(hit->child, hit->worldMtx, TRUE);
        }
        if (hit->sibling != NULL) {
            hitReCalcMatrix2(hit->sibling, mtx, recursion);
        }
    } else {
        if (hit->child != NULL) {
            hitReCalcMatrix2(hit->child, hit->worldMtx, recursion);
        }
        if (hit->sibling != NULL) {
            hitReCalcMatrix2(hit->sibling, mtx, recursion);
        }
    }
}

/** Reads a fixed-point vertex component through the GQR the map vertex data uses. */
static inline f32 hitDequant(s16* base, s32 idx) {
    return __OSs16tof32(base + idx);
}

/**
 * Transforms all of hit's map triangles to world space and stores each with its edges and normal;
 * returns how many have a non-zero normal.
 */
static s32 hitCalcVtxPosition(HitEntry* hit) {
    s32 i;
    Vec a;
    MapWork* wp;
    Vec b;
    Vec c;
    s32 j;
    s32 k;
    s32 stride;
    s32 count = 0;
    MapFileMesh* mesh;

    // FAKE: NULL check through stride gives stride an early web (the packed stride becomes a split @ temp, target r19);
    // the dead int guard (COLOURING M) keeps stride as the compared operand so the pointer compare stays cmplwi
    stride = (s32)(AddrWord)hit->vectors;
    i = 0;
    if (i != 0) {
        stride = stride;
    }
    if ((void*)(AddrWord)stride == NULL) {
        return 0;
    }
    for (i = 0; i < hit->joint->partCount; i++) {
        mesh = hit->joint->parts[i].mesh;
        if (mesh == NULL) {
            continue;
        }
        if (!mesh->isPackedDisplay) {
            MapRawDL* list;
            s16 i1;
            s16 i2;
            HitVector* vec;
            Vec* pos;
            k = 0; // FAKE: dead store, references k before j's first use so the packed k/counter split temps get the target r18/r17
            for (j = 0; j < mesh->displayListCount; j++) {
                list = mesh->displayLists.normalLists[j];
                for (k = 0; k < list->count - 2; k++) {
                    s16* idx;
                    idx = &list->vtx[k].pos;
                    i1 = *(s16*)((u8*)list + (k + 1) * sizeof(MapVtxRec) + offsetof(MapRawDL, vtx)); // FAKE: the next two strip vertices by byte offset ((k + n) * size + 4), which keeps the target's mulli/strength reduction; list->vtx[k + n].pos schedules differently
                    i2 = *(s16*)((u8*)list + (k + 2) * sizeof(MapVtxRec) + offsetof(MapRawDL, vtx));
                    vec = &hit->vectors[count++];
                    pos = (Vec*)mesh->vcdTable->positions->data;
                    MTXMultVec(hit->worldMtx, &pos[*idx], &vec->v0);
                    MTXMultVec(hit->worldMtx, &pos[!(k & 1) ? i2 : i1], &vec->v1);
                    MTXMultVec(hit->worldMtx, &pos[!(k & 1) ? i1 : i2], &vec->v2);
                    PSVECSubtract(&vec->v2, &vec->v0, &vec->edge0);
                    PSVECSubtract(&vec->v0, &vec->v1, &vec->edge1);
                    PSVECSubtract(&vec->v1, &vec->v2, &vec->edge2);
                    PSVECCrossProduct(&vec->edge0, &vec->edge1, &vec->normal);
#ifdef TARGET_PORT
                    if (hit->boxes != NULL) {
                        hitBoxSet(&hit->boxes[count - 1], vec);
                    }
#endif
                }
            }
        } else {
            u32 bit;
            AddrWord m;
            wp = mapGetWork();
            m = 0; // FAKE: popcount accumulated in m (later reused as the i0 pointer) so stride is a single-def web
            for (bit = 0; bit < 12; bit++) {
                m += ((u32)mesh->elementMask >> bit) & 1;
            }
            stride = m * 2;
            for (k = 0; k < mesh->displayListCount; k++) {
                u8* list = (u8*)(AddrWord)mesh->displayLists.packedLists[k].offset;
                bit = HIT_DL_U16(list + 1) - 2; // FAKE: loop bound in the dead popcount counter (its later web becomes an @ temp); (s32) keeps the signed compare
                for (j = 0; j < (s32)bit; j++) {
                    u16 i0;
                    s16* base;
                    BOOL even;
                    u16 i2;
                    s32 o0;
                    s32 o1;
                    s32 o2;
                    u16 i1;
                    register u32 gqr; // an asm operand (HW_SET_GQR5) must be a register variable
                    HitVector* v2;
                    base = (s16*)mesh->vcdTable->positions->data;
                    v2 = &hit->vectors[count];
                    m = (AddrWord)list; // FAKE: m (the popcount counter) reused as the i1/i2/i0 address temp gives the target add list,X; lhz 3 and leaves o1 a single web (o0/o1/base colour r4/r5/r3)
                    m += stride * (j + 1);
                    i1 = HIT_DL_U16(m + 3);
                    m = (AddrWord)list;
                    m += stride * (j + 2);
                    i2 = HIT_DL_U16(m + 3);
                    even = !(j & 1);
                    m = (AddrWord)list;
                    m += j * stride;
                    i0 = HIT_DL_U16(m + 3);
                    o0 = i0 * 3;
                    o1 = (u16)(even ? i2 : i1) * 3;
                    o2 = (u16)(even ? i1 : i2) * 3;
                    gqr = (wp->entries[hit->mapIndex].vcdTable->posFrac << 8) | 7;
                    gqr |= gqr << 16;
                    HW_SET_GQR5(gqr);
                    a.x = hitDequant(base, o0);
                    a.y = hitDequant(base, o0 + 1);
                    a.z = hitDequant(base, o0 + 2);
                    b.x = hitDequant(base, o1);
                    b.y = hitDequant(base, o1 + 1);
                    b.z = hitDequant(base, o1 + 2);
                    c.x = hitDequant(base, o2);
                    c.y = hitDequant(base, o2 + 1);
                    c.z = hitDequant(base, o2 + 2);
                    MTXMultVec(hit->worldMtx, &a, &v2->v0);
                    MTXMultVec(hit->worldMtx, &b, &v2->v1);
                    MTXMultVec(hit->worldMtx, &c, &v2->v2);
                    PSVECSubtract(&v2->v2, &v2->v0, &v2->edge0);
                    PSVECSubtract(&v2->v0, &v2->v1, &v2->edge1);
                    PSVECSubtract(&v2->v1, &v2->v2, &v2->edge2);
                    PSVECCrossProduct(&v2->edge0, &v2->edge1, &v2->normal);
#ifdef TARGET_PORT
                    if (hit->boxes != NULL) {
                        hitBoxSet(&hit->boxes[count], v2);
                    }
#endif
                    if (v2->normal.x || v2->normal.y || v2->normal.z) {
                        count++;
                    }
                }
            }
        }
    }
#ifdef TARGET_PORT
    if (hit->boxes != NULL && hit->sum != NULL) {
        hitSumBuild(hit->sum, hit->boxes, count);
    }
#endif
    return count;
}

/**
 * Ray test for a straight-down ray against one triangle, using its XZ projection:
 * on a hit closer than the best so far it stores the distance,
 * hit point and normal (flipped to face the ray) in query. Single-sided triangles only count from the front.
 */
inline BOOL tempfunc(HitCheckQuery* query, HitVector* vector) {
    Vec toV0;
    Vec toV1;
    Vec toV2;
    f32 dotProduct;
    f32 denom;

    PSVECSubtract(&query->targetPos, &vector->v0, &toV0);
    dotProduct = PSVECDotProduct(&vector->normal, &toV0);
    if (query->singleSided) {
        if (dotProduct < 0.0f) {
            return 0;
        }
        if (((toV0.z * vector->edge0.x) - (toV0.x * vector->edge0.z)) < 0.0f) {
            return 0;
        }
        PSVECSubtract(&query->targetPos, &vector->v1, &toV1);
        if (((toV1.z * vector->edge1.x) - (toV1.x * vector->edge1.z)) < 0.0f) {
            return 0;
        }
        PSVECSubtract(&query->targetPos, &vector->v2, &toV2);
        if (((toV2.z * vector->edge2.x) - (toV2.x * vector->edge2.z)) < 0.0f) {
            return 0;
        }
    } else {
        if ((vector->normal.y * dotProduct) <= 0.0f) {
            return 0;
        }
        if ((dotProduct * ((toV0.z * vector->edge0.x) - (toV0.x * vector->edge0.z))) < 0.0f) {
            return 0;
        }
        PSVECSubtract(&query->targetPos, &vector->v1, &toV1);
        if ((dotProduct * ((toV1.z * vector->edge1.x) - (toV1.x * vector->edge1.z))) < 0.0f) {
            return 0;
        }
        PSVECSubtract(&query->targetPos, &vector->v2, &toV2);
        if ((dotProduct * ((toV2.z * vector->edge2.x) - (toV2.x * vector->edge2.z))) < 0.0f) {
            return 0;
        }
    }
    denom = -vector->normal.y;
    if ((query->targetDistance >= 0.0f) && ((-dotProduct / denom) >= query->targetDistance)) {
        return 0;
    }
    query->targetDistance = -dotProduct / denom;
    query->hitPos.x = query->targetPos.x;
    query->hitPos.y = query->targetPos.y - query->targetDistance;
    query->hitPos.z = query->targetPos.z;
#if VERSION <= VERSION_DEMO_JP
    query->hitNormal = vector->normal;
#endif
    if (dotProduct >= 0.0f) {
        query->hitNormal = vector->normal;
    } else {
        PSVECScale(&vector->normal, &query->hitNormal, -1.0f);
    }
    return 1;
}

/**
 * Like tempfunc, for a straight-up ray (ceilings):
 * stores the distance, hit point and facing normal in query on a closer hit.
 */
inline BOOL tempfunc2(HitCheckQuery* query, HitVector* vector) {
    Vec toV0;
    Vec toV1;
    Vec toV2;
    f32 dotProduct;
    f32 denom;

    PSVECSubtract(&query->targetPos, &vector->v0, &toV0);
    dotProduct = PSVECDotProduct(&vector->normal, &toV0);
    if (query->singleSided) {
        if (dotProduct < 0.0f) {
            return 0;
        }
        if (((toV0.z * vector->edge0.x) - (toV0.x * vector->edge0.z)) > 0.0f) {
            return 0;
        }
        PSVECSubtract(&query->targetPos, &vector->v1, &toV1);
        if (((toV1.z * vector->edge1.x) - (toV1.x * vector->edge1.z)) > 0.0f) {
            return 0;
        }
        PSVECSubtract(&query->targetPos, &vector->v2, &toV2);
        if (((toV2.z * vector->edge2.x) - (toV2.x * vector->edge2.z)) > 0.0f) {
            return 0;
        }
    } else {
        if ((vector->normal.y * dotProduct) >= 0.0f) {
            return 0;
        }
        if ((dotProduct * ((toV0.z * vector->edge0.x) - (toV0.x * vector->edge0.z))) > 0.0f) {
            return 0;
        }
        PSVECSubtract(&query->targetPos, &vector->v1, &toV1);
        if ((dotProduct * ((toV1.z * vector->edge1.x) - (toV1.x * vector->edge1.z))) > 0.0f) {
            return 0;
        }
        PSVECSubtract(&query->targetPos, &vector->v2, &toV2);
        if ((dotProduct * ((toV2.z * vector->edge2.x) - (toV2.x * vector->edge2.z))) > 0.0f) {
            return 0;
        }
    }
    denom = vector->normal.y;
    if ((query->targetDistance >= 0.0f) && ((-dotProduct / denom) >= query->targetDistance)) {
        return 0;
    }
    query->targetDistance = -dotProduct / denom;
    query->hitPos.x = query->targetPos.x;
    query->hitPos.y = query->targetPos.y + query->targetDistance;
    query->hitPos.z = query->targetPos.z;
    if (dotProduct >= 0.0f) {
        query->hitNormal = vector->normal;
    } else {
        PSVECScale(&vector->normal, &query->hitNormal, -1.0f);
    }
    return 1;
}

/**
 * Ray test for a ray in any direction against one triangle:
 * on a hit within range and closer than the best so far stores the distance,
 * hit point and facing normal in query.
 */
inline BOOL tempfunc3(HitCheckQuery* query, HitVector* vector) {
    Vec toV0;
    Vec toV1;
    Vec toV2;
    Vec cross0;
    Vec cross1;
    Vec cross2;
    Vec scaledDir;
    f32 dotProduct;
    f32 dirDotNormal;

    PSVECSubtract(&query->targetPos, &vector->v0, &toV0);
    dotProduct = PSVECDotProduct(&vector->normal, &toV0);
    if (query->singleSided) {
        if (dotProduct < 0.0f) {
            return 0;
        }
        PSVECCrossProduct(&query->targetDir, &vector->edge0, &cross0);
        if (PSVECDotProduct(&toV0, &cross0) < 0.0f) {
            return 0;
        }
        PSVECSubtract(&query->targetPos, &vector->v1, &toV1);
        PSVECCrossProduct(&query->targetDir, &vector->edge1, &cross1);
        if (PSVECDotProduct(&toV1, &cross1) < 0.0f) {
            return 0;
        }
        PSVECSubtract(&query->targetPos, &vector->v2, &toV2);
        PSVECCrossProduct(&query->targetDir, &vector->edge2, &cross2);
        if (PSVECDotProduct(&toV2, &cross2) < 0.0f) {
            return 0;
        }
        dirDotNormal = PSVECDotProduct(&vector->normal, &query->targetDir);
    } else {
        dirDotNormal = PSVECDotProduct(&vector->normal, &query->targetDir);
        if ((dirDotNormal * dotProduct) >= 0.0f) {
            return 0;
        }
        PSVECCrossProduct(&query->targetDir, &vector->edge0, &cross0);
        if ((dotProduct * PSVECDotProduct(&toV0, &cross0)) < 0.0f) {
            return 0;
        }
        PSVECSubtract(&query->targetPos, &vector->v1, &toV1);
        PSVECCrossProduct(&query->targetDir, &vector->edge1, &cross1);
        if ((dotProduct * PSVECDotProduct(&toV1, &cross1)) < 0.0f) {
            return 0;
        }
        PSVECSubtract(&query->targetPos, &vector->v2, &toV2);
        PSVECCrossProduct(&query->targetDir, &vector->edge2, &cross2);
        if ((dotProduct * PSVECDotProduct(&toV2, &cross2)) < 0.0f) {
            return 0;
        }
    }

    if ((query->targetDistance >= 0.0f) && ((-dotProduct / dirDotNormal) >= query->targetDistance)) {
        return 0;
    }
    query->targetDistance = -dotProduct / dirDotNormal;
    PSVECScale(&query->targetDir, &scaledDir, query->targetDistance);
    PSVECAdd(&query->targetPos, &scaledDir, &query->hitPos);
    if (dotProduct >= 0.0f) {
        query->hitNormal = vector->normal;
    } else {
        PSVECScale(&vector->normal, &query->hitNormal, -1.0f);
    }
    return 1;
}

#if VERSION <= VERSION_DEMO_JP
/** The demo walks every map entry's hit objects (no active list) and has no separate straight-up case. */
HitEntry* hitCheckVecFilter(HitCheckQuery* query, HitFilterCallback callback) {
    HitVector* vector2;
    HitVector* vector3;
    MapEntry* map = mapGetWork()->entries;
    HitEntry* hit2;
    HitEntry* hit3;
    HitEntry* hit;
    s32 k;
    s32 hitIdx;
    s32 i;
    f32 distance;
    s32 j;
    f32 minDist;
    HitVector* vector;
    MapEntry* mapEntry;
    s32 mapIdx;
    f32 reach;
    f32 temp;

    Vec position;
    Vec hitNormalTmp;
    Vec normal;
    Vec endPos;

    if (!PSVECSquareMag(&query->targetDir)) {
        return NULL;
    }
    minDist = -1.0f;
    hitIdx = -1;
    temp = 0.5f;
    reach = query->targetDistance * temp;
    PSVECScale(&query->targetDir, &endPos, reach);
    PSVECAdd(&query->targetPos, &endPos, &endPos);
    if (query->targetDir.x == 0.0f && query->targetDir.y == -1.0f && query->targetDir.z == 0.0f) {
        for (mapEntry = map, i = 0; i < map->count; mapEntry++, i++) {
            for (j = 0, hit = mapEntry->hitEntries; j < mapEntry->hitNumJoints; j++, hit++) {
                if (hit->flags & (HIT_FLAG_NO_GEOMETRY | HIT_FLAG_DELETED | HIT_FLAG_OFF)) {
                    continue;
                }
                if (callback != NULL && !callback(query, hit)) {
                    continue;
                }
                if (PSVECDistance(&endPos, &hit->centerWorld) > reach + hit->radius) {
                    continue;
                }
                if (hit->joint->drawMode->cullMode == 1) {
                    query->singleSided = 1;
                } else {
                    query->singleSided = 0;
                }
                vector = hit->vectors;
                for (k = 0; k < hit->vectorCount; k++, vector++) {
                    if (query->singleSided == 0 || !(PSVECDotProduct(&vector->normal, &query->targetDir) >= 0.0f)) {
                        if (tempfunc(query, vector) && (minDist < 0.0f || minDist > query->targetDistance)) {
                            minDist = query->targetDistance;
                            hitIdx = j;
                            mapIdx = i;
                            distance = minDist;
                            position = query->hitPos;
                            hitNormalTmp = query->hitNormal;
                        }
                    }
                }
            }
        }
    } else if (query->targetDir.y == 0.0f) {
        for (mapEntry = map, i = 0; i < map->count; mapEntry++, i++) {
            for (j = 0, hit2 = mapEntry->hitEntries; j < mapEntry->hitNumJoints; j++, hit2++) {
                if (hit2->flags & (HIT_FLAG_NO_GEOMETRY | HIT_FLAG_DELETED | HIT_FLAG_OFF)) {
                    continue;
                }
                if (callback != NULL && !callback(query, hit2)) {
                    continue;
                }
                if (PSVECDistance(&endPos, &hit2->centerWorld) > reach + hit2->radius) {
                    continue;
                }
                if (hit2->joint->drawMode->cullMode == 1) {
                    query->singleSided = 1;
                } else {
                    query->singleSided = 0;
                }
                vector2 = hit2->vectors;
                for (k = 0; k < hit2->vectorCount; k++, vector2++) {
                    if (query->singleSided == 0 || !(PSVECDotProduct(&vector2->normal, &query->targetDir) >= 0.0f)) {
                        if (checkTriVec_xz(query, vector2) && (minDist < 0.0f || minDist > query->targetDistance)) {
                            minDist = query->targetDistance;
                            hitIdx = j;
                            mapIdx = i;
                            distance = minDist;
                            position = query->hitPos;
                            hitNormalTmp = query->hitNormal;
                        }
                    }
                }
            }
        }
    } else {
        for (mapEntry = map, i = 0; i < map->count; mapEntry++, i++) {
            for (j = 0, hit3 = mapEntry->hitEntries; j < mapEntry->hitNumJoints; j++, hit3++) {
                if (hit3->flags & (HIT_FLAG_NO_GEOMETRY | HIT_FLAG_DELETED | HIT_FLAG_OFF)) {
                    continue;
                }
                if (callback != NULL && !callback(query, hit3)) {
                    continue;
                }
                if (PSVECDistance(&endPos, &hit3->centerWorld) > reach + hit3->radius) {
                    continue;
                }
                if (hit3->joint->drawMode->cullMode == 1) {
                    query->singleSided = 1;
                } else {
                    query->singleSided = 0;
                }
                vector3 = hit3->vectors;
                for (k = 0; k < hit3->vectorCount; k++, vector3++) {
                    if (query->singleSided == 0 || !(PSVECDotProduct(&vector3->normal, &query->targetDir) >= 0.0f)) {
                        if (tempfunc3(query, vector3) && (minDist < 0.0f || minDist > query->targetDistance)) {
                            minDist = query->targetDistance;
                            hitIdx = j;
                            mapIdx = i;
                            distance = minDist;
                            position = query->hitPos;
                            hitNormalTmp = query->hitNormal;
                        }
                    }
                }
            }
        }
    }
    if (hitIdx < 0) {
        return NULL;
    }
    PSVECNormalize(&hitNormalTmp, &normal);
    query->targetDistance = distance;
    query->hitPos = position;
    query->hitNormal = normal;
    return &map[mapIdx].hitEntries[hitIdx];
}
#else
/**
 * Casts the ray in query (targetPos, targetDir, targetDistance) against every collision object on the active
 * list that callback accepts, skipping objects whose bounding sphere is out of reach,
 * and returns the closest object hit with its point, normal and distance in query; NULL if nothing is hit.
 * Horizontal, straight-down and straight-up rays use the cheaper special-case tests.
 * The demo version above walks every object instead.
 */
#ifdef TARGET_PORT
#endif
#ifdef TARGET_PORT
#define HIT_NEXT() (entry = dcOk ? hdcNext(&di, &endPos, reach) : entry->nextActive)
#else
#define HIT_NEXT() (entry = entry->nextActive)
#endif
#ifdef TARGET_PORT
/* fast: switch hitfast (cheap squared sphere reject before the filter, per-triangle box reject before the exact test) */
static HitEntry* hitCheckVecFilter_impl(HitCheckQuery* query, HitFilterCallback callback, int fast) {
#else
HitEntry* hitCheckVecFilter(HitCheckQuery* query, HitFilterCallback callback) { // 1:1
#endif
    f32 temp;
    HitVector* vector;
    Vec position;
    Vec hitNormalTmp;
    Vec normal;
    Vec endPos;
    HitEntry* entry;
    HitEntry* closest;
    int i;
    f32 distance;
    f32 minDist;
    HitVector* vec;
    f32 reach;
#ifdef TARGET_PORT
    HfRay hf;
    HitBox* bx;
    BOOL hfLim = FALSE;
    BOOL dcOk = FALSE;
    s32 di = -1;
    s32 t, cnt;
    const u32* lst;
#endif

#ifdef TARGET_PORT
    if (port_gamecnt_on()) {
        port_cnt_hitvec();
    }
#endif
    mapGetWork();
    closest = NULL;
    if (!PSVECSquareMag(&query->targetDir)) {
        return NULL;
    }
    minDist = -1.0f;
    temp = 0.5f;
    reach = query->targetDistance * temp;
    PSVECScale(&query->targetDir, &endPos, reach);
    PSVECAdd(&query->targetPos, &endPos, &endPos);
    entry = hitActiveListTop;
#ifdef TARGET_PORT
    if (s_dc.valid) {
        dcOk = TRUE;
        if (s_dc.dirty) {
            hdcRefresh();
        }
        entry = hdcNext(&di, &endPos, reach);
    }
    if (fast) {
        /* a segment of limited length (targetDistance >= 0); an unlimited ray gets the entry skip only */
        hfLim = query->targetDistance >= 0.0f && reach - reach == 0.0f;
        hf.m = endPos;
        PSVECScale(&query->targetDir, &hf.hs, reach);
        hf.ha.x = HF_ABS(hf.hs.x);
        hf.ha.y = HF_ABS(hf.hs.y);
        hf.ha.z = HF_ABS(hf.hs.z);
        {
            f32 dm = query->targetDir.x < 0.0f ? -query->targetDir.x : query->targetDir.x;
            f32 dy = query->targetDir.y < 0.0f ? -query->targetDir.y : query->targetDir.y;
            f32 dz = query->targetDir.z < 0.0f ? -query->targetDir.z : query->targetDir.z;
            f32 sc;
            dm = dy > dm ? dy : dm;
            dm = dz > dm ? dz : dm;
            sc = 4096.0f / dm; /* dm > 0: the direction is not zero */
            hf.di[0] = (s32)(query->targetDir.x * sc);
            hf.di[1] = (s32)(query->targetDir.y * sc);
            hf.di[2] = (s32)(query->targetDir.z * sc);
            hf.thr = (s32)(3.81f * sc * sqrtf(PSVECSquareMag(&query->targetDir))) + 16;
        }
    }
#endif
    if (query->targetDir.y == 0.0f) {
        while (entry != NULL) {
            PGT(vis);
#ifdef TARGET_PORT
            if (fast && hf_sph_out(&endPos, entry, reach)) {
                HIT_NEXT();
                continue;
            }
            bx = fast ? entry->boxes : NULL;
#endif
            if (callback == NULL || callback(query, entry)) {
                PGT(fil);
                if (!(PSVECDistance(&endPos, &entry->centerWorld) > reach + entry->radius)) {
                    PGT(sph);
                    PGTN(tri, entry->vectorCount);
                    if (entry->joint->drawMode->cullMode == 1) {
                        query->singleSided = 1;
                    } else {
                        query->singleSided = 0;
                    }
                    vec = entry->vectors;
#ifdef TARGET_PORT
                    cnt = entry->vectorCount;
                    lst = NULL;
                    if (bx != NULL && hfLim && entry->sum != NULL) {
                        u32 sk = he_skip_xz(entry->sum, &hf);
                        if (sk == 3) {
                            cnt = 0;
                        } else if (sk == 1) {
                            lst = entry->sum->ol;
                            cnt = (s32)entry->sum->no;
                        } else if (sk == 2) {
                            lst = entry->sum->fl;
                            cnt = (s32)entry->sum->nf;
                        }
                    }
                    for (t = 0; t < cnt; t++) {
                        i = lst != NULL ? (s32)lst[t] : t;
                        vec = entry->vectors + i;
#else
                    for (i = 0; i < entry->vectorCount; i++, vec++) {
#endif
#ifdef TARGET_PORT
                        if (bx != NULL && hfLim && hf_miss_xz(&bx[i], &hf)) {
                            continue;
                        }
#endif
                        if ((query->singleSided == 0) ||
                            !(PSVECDotProduct(&vec->normal, &query->targetDir) >= 0.0f)) {
                            PGT(tested);
                            if (checkTriVec_xz(query, vec) && (minDist < 0.0f || minDist > query->targetDistance)) {
                                minDist = query->targetDistance;
                                closest = entry;
                                distance = minDist;
                                position = query->hitPos;
                                hitNormalTmp = query->hitNormal;
                            }
                        }
                    }
                }
            }
            HIT_NEXT();
        }
    } else if (query->targetDir.x == 0.0f && query->targetDir.z == 0.0f) {
        if (query->targetDir.y == -1.0f) {
            while (entry != NULL) {
                PGT(vis);
#ifdef TARGET_PORT
                if (fast && hf_sph_out(&endPos, entry, reach)) {
                    HIT_NEXT();
                    continue;
                }
                bx = fast ? entry->boxes : NULL;
#endif
                if (callback == NULL || callback(query, entry)) {
                    PGT(fil);
                    if (!(PSVECDistance(&endPos, &entry->centerWorld) > reach + entry->radius)) {
                        PGT(sph);
                        PGTN(tri, entry->vectorCount);
                        if (entry->joint->drawMode->cullMode == 1) {
                            query->singleSided = 1;
                        } else {
                            query->singleSided = 0;
                        }
                        vector = entry->vectors;
#ifdef TARGET_PORT
                        cnt = entry->vectorCount;
                        lst = NULL;
                        if (bx != NULL && entry->sum != NULL) {
                            f32 ylo_ = hfLim ? query->targetPos.y - hf.ha.y * 2.0f : -1.0e30f;
                            f32 yhi_ = query->targetPos.y;
                            u32 sk = he_skip_ud(entry->sum, &query->targetPos, ylo_, yhi_);
                            if (sk != 0) {
                                lst = entry->sum->ol;
                                cnt = (s32)entry->sum->no;
                            }
                        }
                        for (t = 0; t < cnt; t++) {
                            i = lst != NULL ? (s32)lst[t] : t;
                            vector = entry->vectors + i;
#else
                        for (i = 0; i < entry->vectorCount; i++, vector++) {
#endif
#ifdef TARGET_PORT
                            if (bx != NULL && hf_miss_ud(&bx[i], &query->targetPos,
                                                         hfLim ? query->targetPos.y - hf.ha.y * 2.0f : -1.0e30f,
                                                         query->targetPos.y)) {
                                continue;
                            }
#endif
                            if (query->singleSided == 0 || !(vector->normal.y <= 0.0f)) {
                                PGT(tested);
                                if (tempfunc(query, vector) && (minDist < 0.0f || minDist > query->targetDistance)) {
                                    minDist = query->targetDistance;
                                    closest = entry;
                                    distance = minDist;
                                    position = query->hitPos;
                                    hitNormalTmp = query->hitNormal;
                                }
                            }
                        }
                    }
                }
                HIT_NEXT();
            }
        } else if (query->targetDir.y == 1.0f) {
            while (entry != NULL) {
                PGT(vis);
#ifdef TARGET_PORT
                if (fast && hf_sph_out(&endPos, entry, reach)) {
                    HIT_NEXT();
                    continue;
                }
                bx = fast ? entry->boxes : NULL;
#endif
                if (callback == NULL || callback(query, entry)) {
                    PGT(fil);
                    if (!(PSVECDistance(&endPos, &entry->centerWorld) > reach + entry->radius)) {
                        PGT(sph);
                        PGTN(tri, entry->vectorCount);
                        if (entry->joint->drawMode->cullMode == 1) {
                            query->singleSided = 1;
                        } else {
                            query->singleSided = 0;
                        }
                        vector = entry->vectors;
#ifdef TARGET_PORT
                        cnt = entry->vectorCount;
                        lst = NULL;
                        if (bx != NULL && entry->sum != NULL) {
                            f32 ylo_ = query->targetPos.y;
                            f32 yhi_ = hfLim ? query->targetPos.y + hf.ha.y * 2.0f : 1.0e30f;
                            u32 sk = he_skip_ud(entry->sum, &query->targetPos, ylo_, yhi_);
                            if (sk != 0) {
                                lst = entry->sum->ol;
                                cnt = (s32)entry->sum->no;
                            }
                        }
                        for (t = 0; t < cnt; t++) {
                            i = lst != NULL ? (s32)lst[t] : t;
                            vector = entry->vectors + i;
#else
                        for (i = 0; i < entry->vectorCount; i++, vector++) {
#endif
#ifdef TARGET_PORT
                            if (bx != NULL && hf_miss_ud(&bx[i], &query->targetPos, query->targetPos.y,
                                                         hfLim ? query->targetPos.y + hf.ha.y * 2.0f : 1.0e30f)) {
                                continue;
                            }
#endif
                            if (query->singleSided == 0 || !(vector->normal.y >= 0.0f)) {
                                PGT(tested);
                                if (tempfunc2(query, vector) && (minDist < 0.0f || minDist > query->targetDistance)) {
                                    minDist = query->targetDistance;
                                    closest = entry;
                                    distance = minDist;
                                    position = query->hitPos;
                                    hitNormalTmp = query->hitNormal;
                                }
                            }
                        }
                    }
                }
                HIT_NEXT();
            }
        } else {
            goto check_entries;
        }
    } else {
    check_entries:
        while (entry != NULL) {
            PGT(vis);
#ifdef TARGET_PORT
            if (fast && hf_sph_out(&endPos, entry, reach)) {
                HIT_NEXT();
                continue;
            }
            bx = fast ? entry->boxes : NULL;
#endif
            if (callback == NULL || callback(query, entry)) {
                PGT(fil);
                if (!(PSVECDistance(&endPos, &entry->centerWorld) > (reach + entry->radius))) {
                    PGT(sph);
                    PGTN(tri, entry->vectorCount);
                    if (entry->joint->drawMode->cullMode == 1) {
                        query->singleSided = 1;
                    } else {
                        query->singleSided = 0;
                    }
                    vector = entry->vectors;
                    for (i = 0; i < entry->vectorCount; i++, vector++) {
#ifdef TARGET_PORT
                        if (bx != NULL && hfLim && hf_miss_gen(&bx[i], &hf)) {
                            continue;
                        }
#endif
                        if (query->singleSided == 0 || !(PSVECDotProduct(&vector->normal, &query->targetDir) >= 0.0f)) {
                            PGT(tested);
                            if (tempfunc3(query, vector) && (minDist < 0.0f || minDist > query->targetDistance)) {
                                minDist = query->targetDistance;
                                closest = entry;
                                distance = minDist;
                                position = query->hitPos;
                                hitNormalTmp = query->hitNormal;
                            }
                        }
                    }
                }
            }
            HIT_NEXT();
        }
    }
    if (closest == NULL) {
        return NULL;
    }
    PSVECNormalize(&hitNormalTmp, &normal);
    query->targetDistance = distance;
    query->hitPos = position;
    query->hitNormal = normal;
    return closest;
}
#endif
#ifdef TARGET_PORT
/* Switch hitbatch (TEMPORARY, Debug mode only, docs/PORT_3DS_ICACHE_CORE0.md section "hitbatch"). Mario's wall checks cast 8 to 32
   short horizontal rays from one spot (marioChkWallAround: two heights x up to 8 directions; searchFrontWall: up to 12). Each ray walks the
   entry list and the triangle boxes of every entry it reaches. hitBatchBegin walks the entries once for all rays of the call
   (the union of the segments' boxes, grown by 0.1), keeps per entry the triangles whose box (grown by HF_E) meets the union, in the
   entry order and the triangle order, and registers the rays. A ray of the call that comes to hitCheckVecFilter with the same filter and the same
   position, direction and distance is then tested against the kept lists only: the same sphere test per entry, the same per-triangle box
   reject, the same exact test and tie rule, so its answer equals the walk of the whole list (a dropped triangle is out of every segment's
   box, so the exact test rejects it). Any other ray, and any ray after an overflow of the scratch, takes the normal path.
   1 = batch, 2 = verify (both paths on every registered ray, the original's answer is used, differences logged). */
#define HB_RAYS 32
#define HB_ENT 48
#define HB_TRI 2048
typedef struct HbEnt {
    HitEntry* e;
    u16 first, cnt;
    u8 single;
} HbEnt;
static struct {
    s32 mode; /* -1 unread */
    BOOL on;
    HitFilterCallback cb;
    s32 nr, ne, nt, next;
    Vec rp[HB_RAYS], rd[HB_RAYS];
    f32 rdist[HB_RAYS];
    HbEnt ent[HB_ENT];
    u16 tri[HB_TRI];
    u32 begins, ovfl, rays, differ, ents, tris;
} s_hb = {-1};

s32 hitBatchMode(void);
void hitBatchBegin(const Vec* pos, const Vec* dir, const f32* dist, s32 n, HitFilterCallback cb);
void hitBatchEnd(void);

s32 hitBatchMode(void) {
    if (s_hb.mode < 0) {
        s32 m = plat_switch_int("hitbatch", 0);
        s_hb.mode = (m < 0 || m > 2) ? 0 : m;
        if (s_hb.mode != 0) {
            PLOG_I("hitbatch=%d (temporary switch): Mario's wall rays share one entry/triangle gather%s", (int)s_hb.mode,
                   s_hb.mode == 2 ? " (verify)" : "");
        }
    }
    return s_hb.mode;
}

void hitBatchEnd(void) {
    s_hb.on = FALSE;
}

void hitBatchBegin(const Vec* pos, const Vec* dir, const f32* dist, s32 n, HitFilterCallback cb) {
    HitEntry* entry;
    HitCheckQuery dq;
    Vec lo, hi, ctr;
    f32 R, ex, ey, ez;
    s32 i, k, nr = 0, di = -1;
    BOOL dcOk = FALSE;
    const HitBox* bx;

    s_hb.on = FALSE;
    if (hitBatchMode() == 0 || n <= 0 || n > HB_RAYS) {
        return;
    }
    lo = (Vec){1.0e30f, 1.0e30f, 1.0e30f};
    hi = (Vec){-1.0e30f, -1.0e30f, -1.0e30f};
    for (i = 0; i < n; i++) {
        f32 d = dist[i];
        f32 sq = dir[i].x * dir[i].x + dir[i].z * dir[i].z;
        const f32* p = &pos[i].x;
        const f32* dd = &dir[i].x;
        /* horizontal, finite, non-negative length: the case hitfast's limited segment handles */
        if (!(d >= 0.0f && d - d == 0.0f) || dir[i].y != 0.0f || !(sq > 0.0f && sq - sq == 0.0f) ||
            !(p[0] - p[0] == 0.0f && p[1] - p[1] == 0.0f && p[2] - p[2] == 0.0f)) {
            continue;
        }
        for (k = 0; k < 3; k++) {
            f32 a = p[k], b = p[k] + dd[k] * d;
            f32 l = a < b ? a : b;
            f32 h = a < b ? b : a;
            if (l < (&lo.x)[k]) {
                (&lo.x)[k] = l;
            }
            if (h > (&hi.x)[k]) {
                (&hi.x)[k] = h;
            }
        }
        s_hb.rp[nr] = pos[i];
        s_hb.rd[nr] = dir[i];
        s_hb.rdist[nr] = d;
        nr++;
    }
    if (nr == 0) {
        return;
    }
    for (k = 0; k < 3; k++) {
        (&lo.x)[k] -= 0.1f;
        (&hi.x)[k] += 0.1f;
    }
    ctr.x = 0.5f * (lo.x + hi.x);
    ctr.y = 0.5f * (lo.y + hi.y);
    ctr.z = 0.5f * (lo.z + hi.z);
    ex = 0.5f * (hi.x - lo.x);
    ey = 0.5f * (hi.y - lo.y);
    ez = 0.5f * (hi.z - lo.z);
    R = sqrtf(ex * ex + ey * ey + ez * ez) + 0.1f;
    memset(&dq, 0, sizeof(dq));
    s_hb.nr = nr;
    s_hb.ne = 0;
    s_hb.nt = 0;
    s_hb.next = 0;
    s_hb.cb = cb;
    s_hb.begins++;
    entry = hitActiveListTop;
    if (s_dc.valid) {
        dcOk = TRUE;
        if (s_dc.dirty) {
            hdcRefresh();
        }
        entry = hdcNext(&di, &ctr, R);
    } else {
        for (; entry != NULL; entry = entry->nextActive) {
            f32 r = R + entry->radius;
            f32 dx = ctr.x - entry->centerWorld.x;
            f32 dy = ctr.y - entry->centerWorld.y;
            f32 dz = ctr.z - entry->centerWorld.z;
            if (!(r >= 0.0f && dx * dx + dy * dy + dz * dz > r * r * 1.001f)) {
                break;
            }
        }
    }
    while (entry != NULL) {
        if (cb == NULL || cb(&dq, entry)) {
            s32 vc = entry->vectorCount;
            const u32* lst = NULL;
            s32 cnt = vc;
            u16 first = (u16)s_hb.nt;
            s32 kept = 0;
            bx = entry->boxes;
            if (vc > 0xFFFF) {
                s_hb.ovfl++;
                return;
            }
            if (bx != NULL && entry->sum != NULL) {
                const HitSum* sm = entry->sum;
                BOOL fm = sm->nf == 0 || sm->flo[0] > hi.x || sm->fhi[0] < lo.x || sm->flo[1] > hi.y ||
                          sm->fhi[1] < lo.y || sm->flo[2] > hi.z || sm->fhi[2] < lo.z;
                BOOL om = sm->no == 0 || sm->olo[0] > hi.x || sm->ohi[0] < lo.x || sm->olo[1] > hi.y ||
                          sm->ohi[1] < lo.y || sm->olo[2] > hi.z || sm->ohi[2] < lo.z;
                if (fm && om) {
                    cnt = 0;
                } else if (fm) {
                    lst = sm->ol;
                    cnt = (s32)sm->no;
                } else if (om) {
                    lst = sm->fl;
                    cnt = (s32)sm->nf;
                }
            }
            for (i = 0; i < cnt; i++) {
                s32 t = lst != NULL ? (s32)lst[i] : i;
                if (bx != NULL) {
                    const HitBox* b = &bx[t];
                    if (b->c[0] - b->e[0] > hi.x || b->c[0] + b->e[0] < lo.x || b->c[1] - b->e[1] > hi.y ||
                        b->c[1] + b->e[1] < lo.y || b->c[2] - b->e[2] > hi.z || b->c[2] + b->e[2] < lo.z) {
                        continue;
                    }
                }
                if (s_hb.nt >= HB_TRI) {
                    s_hb.ovfl++;
                    return;
                }
                s_hb.tri[s_hb.nt++] = (u16)t;
                kept++;
            }
            if (kept > 0) {
                if (s_hb.ne >= HB_ENT) {
                    s_hb.ovfl++;
                    return;
                }
                s_hb.ent[s_hb.ne].e = entry;
                s_hb.ent[s_hb.ne].first = first;
                s_hb.ent[s_hb.ne].cnt = (u16)kept;
                s_hb.ent[s_hb.ne].single = entry->joint->drawMode->cullMode == 1;
                s_hb.ne++;
            }
        }
        if (dcOk) {
            entry = hdcNext(&di, &ctr, R);
        } else {
            for (entry = entry->nextActive; entry != NULL; entry = entry->nextActive) {
                f32 r = R + entry->radius;
                f32 dx = ctr.x - entry->centerWorld.x;
                f32 dy = ctr.y - entry->centerWorld.y;
                f32 dz = ctr.z - entry->centerWorld.z;
                if (!(r >= 0.0f && dx * dx + dy * dy + dz * dz > r * r * 1.001f)) {
                    break;
                }
            }
        }
    }
    s_hb.ents += (u32)s_hb.ne;
    s_hb.tris += (u32)s_hb.nt;
    s_hb.on = TRUE;
}

/* A registered ray against the kept lists: hitCheckVecFilter_impl's horizontal walk with hitfast's per-triangle reject. */
static HitEntry* hbRay(HitCheckQuery* query) {
    Vec position, hitNormalTmp, normal, endPos;
    HitEntry* closest = NULL;
    f32 distance = 0.0f, minDist = -1.0f, reach;
    HfRay hf;
    s32 e, t;
    f32 dm, dy, dz, sc;

    if (port_gamecnt_on()) {
        port_cnt_hitvec();
    }
    reach = query->targetDistance * 0.5f;
    PSVECScale(&query->targetDir, &endPos, reach);
    PSVECAdd(&query->targetPos, &endPos, &endPos);
    hf.m = endPos;
    PSVECScale(&query->targetDir, &hf.hs, reach);
    hf.ha.x = HF_ABS(hf.hs.x);
    hf.ha.y = HF_ABS(hf.hs.y);
    hf.ha.z = HF_ABS(hf.hs.z);
    dm = query->targetDir.x < 0.0f ? -query->targetDir.x : query->targetDir.x;
    dy = query->targetDir.y < 0.0f ? -query->targetDir.y : query->targetDir.y;
    dz = query->targetDir.z < 0.0f ? -query->targetDir.z : query->targetDir.z;
    dm = dy > dm ? dy : dm;
    dm = dz > dm ? dz : dm;
    sc = 4096.0f / dm;
    hf.di[0] = (s32)(query->targetDir.x * sc);
    hf.di[1] = (s32)(query->targetDir.y * sc);
    hf.di[2] = (s32)(query->targetDir.z * sc);
    hf.thr = (s32)(3.81f * sc * sqrtf(PSVECSquareMag(&query->targetDir))) + 16;
    for (e = 0; e < s_hb.ne; e++) {
        const HbEnt* he = &s_hb.ent[e];
        HitEntry* en = he->e;
        const HitBox* bx = en->boxes;
        HitVector* vecs = en->vectors;
        const u16* ti = &s_hb.tri[he->first];
        if (PSVECDistance(&endPos, &en->centerWorld) > reach + en->radius) {
            continue;
        }
        query->singleSided = he->single;
        for (t = 0; t < he->cnt; t++) {
            s32 i = ti[t];
            HitVector* vec = vecs + i;
            if (bx != NULL && hf_miss_xz(&bx[i], &hf)) {
                continue;
            }
            if (query->singleSided == 0 || !(PSVECDotProduct(&vec->normal, &query->targetDir) >= 0.0f)) {
                if (checkTriVec_xz(query, vec) && (minDist < 0.0f || minDist > query->targetDistance)) {
                    minDist = query->targetDistance;
                    closest = en;
                    distance = minDist;
                    position = query->hitPos;
                    hitNormalTmp = query->hitNormal;
                }
            }
        }
    }
    if (closest == NULL) {
        return NULL;
    }
    PSVECNormalize(&hitNormalTmp, &normal);
    query->targetDistance = distance;
    query->hitPos = position;
    query->hitNormal = normal;
    return closest;
}

/* The index of the registered ray equal to query (position, direction, distance), or -1. */
static s32 hbFind(const HitCheckQuery* q) {
    s32 n = s_hb.nr, k, j = s_hb.next;
    for (k = 0; k < n; k++, j++) {
        if (j >= n) {
            j = 0;
        }
        if (memcmp(&q->targetPos, &s_hb.rp[j], sizeof(Vec)) == 0 &&
            memcmp(&q->targetDir, &s_hb.rd[j], sizeof(Vec)) == 0 &&
            memcmp(&q->targetDistance, &s_hb.rdist[j], sizeof(f32)) == 0) {
            s_hb.next = j + 1;
            return j;
        }
    }
    return -1;
}
#endif
#ifdef TARGET_PORT
/* hitfast=2: runs the original and the fast path on copies of the query and compares the answer (hit flag, entry,
   distance, hit position, normal, the whole query) byte for byte; the original's answer is the one the game gets. */
static HitEntry* hitCheckVecFilter_run(HitCheckQuery* query, HitFilterCallback callback) {
    s32 mode = hitfastMode();
    HitCheckQuery qa;
    HitEntry *ra, *rb;
    if (s_hb.on && callback == s_hb.cb && hbFind(query) >= 0) {
        s_hb.rays++;
        if (s_hb.mode == 2) {
            HitCheckQuery qb = *query;
            ra = hitCheckVecFilter_impl(query, callback, 0);
            rb = hbRay(&qb);
            if (ra != rb || (ra != NULL && (memcmp(&query->targetDistance, &qb.targetDistance, sizeof(f32)) != 0 ||
                                            memcmp(&query->hitPos, &qb.hitPos, sizeof(Vec)) != 0 ||
                                            memcmp(&query->hitNormal, &qb.hitNormal, sizeof(Vec)) != 0))) {
                s_hb.differ++;
                if (s_hb.differ <= 8) {
                    PLOG_W("hitbatch verify: mismatch ray %lu (orig %p batch %p)", (unsigned long)s_hb.rays, (void*)ra,
                           (void*)rb);
                }
            }
            if ((s_hb.rays & 0x3FFF) == 0) {
                PLOG_I("[HITBATCH] verify: %lu rays, mismatch %lu, overflow %lu", (unsigned long)s_hb.rays,
                       (unsigned long)s_hb.differ, (unsigned long)s_hb.ovfl);
            }
            return ra;
        }
        return hbRay(query);
    }
    if (mode != 2) {
        return hitCheckVecFilter_impl(query, callback, mode);
    }
    qa = *query;
    ra = hitCheckVecFilter_impl(query, callback, 0);
    rb = hitCheckVecFilter_impl(&qa, callback, 1);
    s_hf_calls++;
    if (ra != rb || (ra != NULL && memcmp(query, &qa, sizeof(HitCheckQuery)) != 0)) {
        s_hf_differ++;
        if (s_hf_differ <= 8) {
            PLOG_W("hitfast verify: differ at call %lu (orig %p fast %p)", (unsigned long)s_hf_calls, (void*)ra, (void*)rb);
        }
    }
    if ((s_hf_calls & 0xFFF) == 0) {
        PLOG_I("[HITFAST] verify: %lu rays, differ %lu", (unsigned long)s_hf_calls, (unsigned long)s_hf_differ);
    }
    return ra;
}

/* Debug-mode collision census (port3ds/game/gametime.c): calls, ticks, entries and triangles walked, per running slot. */
HitEntry* hitCheckVecFilter(HitCheckQuery* query, HitFilterCallback callback) {
    HitEntry* r;
    u64 t0, h;
    int cls;
    u32 w[9];
    if (port_gt_on <= 0) {
        return hitCheckVecFilter_run(query, callback);
    }
    port_gt_acc = (PortGtHv){0};
    cls = query->targetDir.y == 0.0f ? 0 : (query->targetDir.x == 0.0f && query->targetDir.z == 0.0f ? (query->targetDir.y == -1.0f ? 1 : (query->targetDir.y == 1.0f ? 2 : 3)) : 3);
    memcpy(&w[0], &query->targetPos, 12); /* the query's inputs: pos, dir, distance, user words, and the filter */
    memcpy(&w[3], &query->targetDir, 12);
    memcpy(&w[6], &query->targetDistance, 4);
    w[7] = (u32)query->user0 ^ ((u32)query->user1 * 31u);
    w[8] = (u32)(AddrWord)callback;
    h = 0xCBF29CE484222325ull;
    for (int k = 0; k < 9; k++) {
        h = (h ^ w[k]) * 0x100000001B3ull;
    }
    t0 = port_gt_t0();
    r = hitCheckVecFilter_run(query, callback);
    port_gt_hv_end(cls, t0, h, r != NULL, __builtin_return_address(0));
    return r;
}
#endif

HitEntry* hitCheckFilter(HitFilterCallback callback, f32* hitX, f32* hitY, f32* hitZ, f32* distance, f32* hitNX,
                         f32* hitNY, f32* hitNZ, f32 x, f32 y, f32 z, f32 nx, f32 ny, f32 nz) { // 1:1
    HitCheckQuery temp;
    HitCheckQuery* query = &temp;
    HitEntry* entry;

    query->targetPos = (Vec){x, y, z};
    query->targetDir = (Vec){nx, ny, nz};
    query->targetDistance = *distance;
    entry = hitCheckVecFilter(query, callback);
    if (entry == NULL) {
        return NULL;
    }
    *distance = query->targetDistance;
    *hitX = query->hitPos.x;
    *hitY = query->hitPos.y;
    *hitZ = query->hitPos.z;
    *hitNX = query->hitNormal.x;
    *hitNY = query->hitNormal.y;
    *hitNZ = query->hitNormal.z;
    return entry;
}

/**
 * Ray test for a horizontal ray against one triangle (walls):
 * on a hit closer than the best so far stores the distance, hit point and facing normal in query.
 */
static BOOL checkTriVec_xz(HitCheckQuery* query, HitVector* vector) {
    Vec v1, v2, v3;
    f32 cosAngle;
    f32 distToTrianglePlane;

    PSVECSubtract(&query->targetPos, &vector->v0, &v1);
    distToTrianglePlane = PSVECDotProduct(&vector->normal, &v1);
    if (query->singleSided != 0) {
        if (distToTrianglePlane < 0.0f) {
            return FALSE;
        }
        if ((v1.x * (-vector->edge0.y * query->targetDir.z)) +
                (v1.y * ((vector->edge0.x * query->targetDir.z) - (vector->edge0.z * query->targetDir.x))) +
                (v1.z * (vector->edge0.y * query->targetDir.x)) <
            0.0f) {
            return FALSE;
        }
        PSVECSubtract(&query->targetPos, &vector->v1, &v2);
        if ((v2.x * (-vector->edge1.y * query->targetDir.z)) +
                (v2.y * ((vector->edge1.x * query->targetDir.z) - (vector->edge1.z * query->targetDir.x))) +
                (v2.z * (vector->edge1.y * query->targetDir.x)) <
            0.0f) {
            return FALSE;
        }
        PSVECSubtract(&query->targetPos, &vector->v2, &v3);
        if ((v3.x * (-vector->edge2.y * query->targetDir.z)) +
                (v3.y * ((vector->edge2.x * query->targetDir.z) - (vector->edge2.z * query->targetDir.x))) +
                (v3.z * (vector->edge2.y * query->targetDir.x)) <
            0.0f) {
            return FALSE;
        }
    } else {
        if (((vector->normal.x * query->targetDir.x) + (vector->normal.z * query->targetDir.z)) * distToTrianglePlane >=
            0.0f) {
            return FALSE;
        }
        if (((v1.x * (-vector->edge0.y * query->targetDir.z)) +
             (v1.y * ((vector->edge0.x * query->targetDir.z) - (vector->edge0.z * query->targetDir.x))) +
             (v1.z * (vector->edge0.y * query->targetDir.x))) *
                distToTrianglePlane <
            0.0f) {
            return FALSE;
        }
        PSVECSubtract(&query->targetPos, &vector->v1, &v2);
        if (((v2.x * (-vector->edge1.y * query->targetDir.z)) +
             (v2.y * ((vector->edge1.x * query->targetDir.z) - (vector->edge1.z * query->targetDir.x))) +
             (v2.z * (vector->edge1.y * query->targetDir.x))) *
                distToTrianglePlane <
            0.0f) {
            return FALSE;
        }
        PSVECSubtract(&query->targetPos, &vector->v2, &v3);
        if (((v3.x * (-vector->edge2.y * query->targetDir.z)) +
             (v3.y * ((vector->edge2.x * query->targetDir.z) - (vector->edge2.z * query->targetDir.x))) +
             (v3.z * (vector->edge2.y * query->targetDir.x))) *
                distToTrianglePlane <
            0.0f) {
            return FALSE;
        }
    }
    cosAngle = (vector->normal.x * query->targetDir.x) + (vector->normal.z * query->targetDir.z);
    if (query->targetDistance >= 0.0f && -distToTrianglePlane / cosAngle >= query->targetDistance) {
        return FALSE;
    }
    query->targetDistance = -distToTrianglePlane / cosAngle;
    query->hitPos.x = query->targetPos.x + (query->targetDir.x * query->targetDistance);
    query->hitPos.y = query->targetPos.y;
    query->hitPos.z = query->targetPos.z + (query->targetDir.z * query->targetDistance);
    if (distToTrianglePlane >= 0.0f) {
        query->hitNormal = vector->normal;
    } else {
        PSVECScale(&vector->normal, &query->hitNormal, -1.0f);
    }
    return TRUE;
}

/** Tells whether the horizontal ray in query hits any triangle of collision object entry. */
BOOL hitCheckVecHitObjXZ(HitCheckQuery* query, HitEntry* entry) { // 1:1
    int i;
    HitVector* vector;

    if (entry->joint->drawMode->cullMode == 1) {
        query->singleSided = 1;
    } else {
        query->singleSided = 0;
    }
    vector = entry->vectors;
#ifdef TARGET_PORT
    if (port_gt_on > 0) {
        port_gt_objxz((u32)entry->vectorCount, __builtin_return_address(0));
    }
#endif
    for (i = 0; i < entry->vectorCount; i++, vector++) {
        if ((query->singleSided == 0 || !(PSVECDotProduct(&vector->normal, &query->targetDir) >= 0.0f)) &&
            checkTriVec_xz(query, vector)) {
            return 1;
        }
    }
    return 0;
}

/** hitCheckAttr's filter: accepts collision objects that have none of the attribute bits in query->user0. */
static BOOL chkFilterAttr(HitCheckQuery* query, HitEntry* entry) { // 1:1
    return (entry->attributes & query->user0) == 0;
}

HitEntry* hitCheckAttr(s32 user0, f32* hitX, f32* hitY, f32* hitZ, f32* distance, f32* hitNX, f32* hitNY, f32* hitNZ,
                       f32 x, f32 y, f32 z, f32 nx, f32 ny, f32 nz) { // 1:1
    HitCheckQuery temp;
    HitCheckQuery* query = &temp;
    HitEntry* entry;

    query->targetPos = (Vec){x, y, z};
    query->targetDir = (Vec){nx, ny, nz};
    query->targetDistance = *distance;
    query->user0 = user0;
    entry = hitCheckVecFilter(query, chkFilterAttr);
    if (entry == NULL) {
        return NULL;
    }
    *distance = query->targetDistance;
    *hitX = query->hitPos.x;
    *hitY = query->hitPos.y;
    *hitZ = query->hitPos.z;
    *hitNX = query->hitNormal.x;
    *hitNY = query->hitNormal.y;
    *hitNZ = query->hitNormal.z;
    return entry;
}

HitEntry* hitCheckSphereFilter(HitFilterCallback callback, f32 x, f32 y, f32 z,
                               f32 distance) { // almost 1:1, stubborn regalloc
    MapEntry* map = mapGetWork()->entries;
    MapEntry* mapEntry = map;
    int i;
    Vec center;
    int j;
    HitEntry* hitObj;
    HitVector* vector;
    f32 minDist;
    s32 objectId;
    s32 fl;
    f32 dist;
    f32 minVecDist;
    f32 radius;
    s32 entryId;
    s32 entryFlags;
    HitCheckQuery temp;
    HitCheckQuery* query;
    HitEntry* bestEntry;

    minDist = -1.0f;
    objectId = -1;
    query = &temp;
    center = (Vec){x, y, z};
#ifdef TARGET_PORT
    u64 port_t0 = port_gt_on > 0 ? port_gt_t0() : 0;
    u32 port_vis = 0;
#endif
    for (i = 0; i < map->count; mapEntry++, i++) {
        hitObj = mapEntry->hitEntries;
        for (j = 0; j < mapEntry->hitNumJoints; j++, hitObj++) {
#ifdef TARGET_PORT
            port_vis++;
#endif
            if ((hitObj->attributes & HIT_ATTR_MOBJ) && (hitObj->joint->partCount != 0)) {
                entryFlags = hitObj->flags;
                if (!(entryFlags & HIT_FLAG_OFF) && !(entryFlags & HIT_FLAG_DELETED)) {
                    dist = PSVECDistance(&center, &hitObj->centerWorld);
                    if (!(dist > (distance + hitObj->radius))) {
                        if (callback == NULL || callback(query, hitObj)) {
                            if (minDist < 0.0f || minDist > dist) {
                                minDist = dist;
                                radius = hitObj->radius;
                                objectId = j;
                                entryId = i;
                            }
                        }
                    }
                }
            }
        }
    }
#ifdef TARGET_PORT
    if (port_gt_on > 0) {
        port_gt_sphere(port_vis, objectId < 0 ? 0 : (u32)map[entryId].hitEntries[objectId].vectorCount, port_t0, __builtin_return_address(0));
    }
#endif
    if (objectId < 0) {
        return 0;
    }
#if VERSION >= VERSION_JP
    if (minDist < (0.5f * radius)) {
        return &map[entryId].hitEntries[objectId];
    }
#endif
    map = &map[entryId];
    bestEntry = &map->hitEntries[objectId];
    PSVECSubtract(&bestEntry->centerWorld, &center, &query->targetDir);
    PSVECNormalize(&query->targetDir, &query->targetDir);
    minVecDist = -1.0f;
    fl = -1;
    query->targetPos = center;
    query->targetDistance = distance;
    if (bestEntry->joint->drawMode->cullMode == 1) {
        query->singleSided = 1;
    } else {
        query->singleSided = 0;
    }
    vector = bestEntry->vectors;
    for (i = 0; i < bestEntry->vectorCount; i++, vector++) {
        if ((query->singleSided == 0) || !(PSVECDotProduct(&vector->normal, &query->targetDir) >= 0.0f)) {
            if (tempfunc3(query, vector) && ((minVecDist < 0.0f) || (minVecDist > query->targetDistance))) {
                minVecDist = query->targetDistance;
                fl = 1;
            }
        }
    }
    if (minVecDist > distance) {
        return 0;
    }
    if (fl < 0) {
        return 0;
    }
    return &map->hitEntries[objectId];
}

/** Returns the live (not deleted) collision object named name in any loaded map, or NULL (also for a NULL name). */
HitEntry* hitNameToPtr(const char* name) { // 1:1
    MapEntry* map;
    MapWork* wp = mapGetWork();
    int j;
    int i;
    HitEntry* hit;

    if (name == NULL) {
        return NULL;
    }
#ifdef TARGET_PORT
    if (port_nameidx_on()) { // mapnameidx (or gamecnt's probe counts): port3ds/game/nameidx.c
        return portHitNameToPtr(wp, name, __builtin_return_address(0));
    }
#endif
    for (i = 0; i < wp->entries->count; i++) {
        map = &wp->entries[i];
        hit = map->hitEntries;
        for (j = 0; j < map->hitNumJoints; j++, hit++) {
            if (!(hit->flags & HIT_FLAG_DELETED) && !strcmp(hit->joint->name, name)) {
                return hit;
            }
        }
    }

    return NULL;
}

/**
 * Adds the world centres of the leaf objects below hit (and of its following siblings when recursing) to
 * position and counts them.
 */
static void hitObjGetPosSub(HitEntry* hit, Vec* position, s32* counter, BOOL recursion) { // 1:1, awful inlining
    Vec center;

    if (hit->child != NULL) {
        hitObjGetPosSub(hit->child, position, counter, 1);
    } else {
        PSMTXMultVec(hit->worldMtx, &hit->centerLocal, &center);
        PSVECAdd(position, &center, position);
        (*counter)++;
    }
    if (recursion) {
        if (hit->sibling != NULL) {
            hitObjGetPosSub(hit->sibling, position, counter, 1);
        }
    }
}

/**
 * Stores in position the average centre of the collision object named name and its leaf objects,
 * e.g. to place an effect or Mario on it; the origin if there is no such object.
 */
void hitObjGetPos(const char* name, Vec* position) { // 1:1
    Vec sum;
    s32 counter;
    HitEntry* hit;

    counter = 0;
    sum = (Vec){0.0f, 0.0f, 0.0f};
    hit = hitNameToPtr(name);
    if (hit == NULL) {
        *position = (Vec){0.0f, 0.0f, 0.0f};
        return;
    }
    hitObjGetPosSub(hit, &sum, &counter, 0);
    PSVECScale(&sum, position, 1.0f / (f32)counter);
}

/**
 * Stores the normal of the first triangle of the collision object named name, normalised;
 * leaves normal unchanged if the object has no geometry.
 */
void hitObjGetNormal(const char* name, Vec* normal) { // 1:1
    HitEntry* hit;

    hit = hitNameToPtr(name);
    if (hit != NULL && hit->joint->partCount > 0) {
        PSVECNormalize(&hit->vectors->normal, normal);
    }
}

#if VERSION <= VERSION_DEMO_JP
/** Returns hit's joint name, or NULL for NULL (the demo has no range check). */
const char* hitGetName(HitEntry* hit) {
    if (hit != NULL) {
        return hit->joint->name;
    }
    return NULL;
}
#else
/**
 * Returns hit's joint name (what cases and scripts compare against), or NULL for NULL.
 * The JP and later releases first check that hit lies inside a loaded map's collision table and return NULL
 * otherwise.
 */
const char* hitGetName(HitEntry* hit) { // 1:1
    MapEntry* map;
    s32 count;
    int i;
    u8* start;
    u32 size;

    if (hit == NULL) {
        return NULL;
    }
    map = mapGetWork()->entries;
    count = map->count;
    for (i = 0; i < count; map++, i++) {
        start = (u8*)map->hitEntries;
        size = OSRoundUp32B((map->hitNumJoints + 0x80) * sizeof(HitEntry));
        if ((u8*)hit >= start && (u8*)hit < start + size) {
            break;
        }
    }
    if (i >= count) {
        return NULL;
    }
    return hit->joint->name;
}
#endif

/** Returns hit's attribute bits, 0 for NULL. */
s32 hitGetAttr(HitEntry* hit) { // 1:1
    return hit != NULL ? hit->attributes : 0;
}

/**
 * Marks hit and its descendants (and following siblings when recursing) as a damaging surface (attribute
 * 0x40000000) with damage as its return point.
 * Map scripts set these through evt_hit_damage_return_set (Pirate's Grotto, Rogueport Sewers, Keelhaul Key,
 * the Palace of Shadow and others); mario.c records such a floor in damageHit and the damage motions put Mario
 * back at its point.
 * They are the hazard water: mot_damage sinks Mario in it and has the Gazigazi bite him (evt_gazigazi).
 */
static void hitDamageReturnSet(HitEntry* hit, HitDamageReturn* damage, BOOL recursion) { // 1:1
    hit->attributes |= HIT_ATTR_DAMAGE_RETURN;
    hit->damage = damage;
    if (hit->child != NULL) {
        hitDamageReturnSet(hit->child, damage, TRUE);
    }
    if (recursion != 0) {
        if (hit->sibling != NULL) {
            hitDamageReturnSet(hit->sibling, damage, TRUE);
        }
    }
}

/**
 * Marks the collision object named name and everything below it as a damaging surface using damage (the spot
 * Mario is put back at afterwards, given as a map object and position).
 */
void hitGrpDamageReturnSet(const char* name, HitDamageReturn* damage) { // 1:1
    HitEntry* hit;

    hit = hitNameToPtr(name);
    if (hit != NULL) {
        hitDamageReturnSet(hit, damage, FALSE);
    }
}

/** Returns the position Mario is put back at after touching damaging surface hit. */
Vec* hitGetDamageReturnPos(HitEntry* hit) {
    return &hit->damage->position;
}

/**
 * Ties the collision object hitName to map object mapobjName,
 * so it follows that object's transform when the object moves (hitBindUpdate);
 * reports a map error for a missing name.
 */
void hitBindMapObj(const char* hitName, const char* mapobjName) {
    HitEntry* hit;
    MapObject* mapObj;

    hit = hitNameToPtr(hitName);
    mapObj = mapGetMapObj(mapobjName);
    if (mapObj == NULL) {
        mapErrorEntry(0, mapobjName);
        return;
    }
    if (hit == NULL) {
        mapErrorEntry(1, hitName);
        return;
    }
    hit->mapObj = mapObj;
    hit->flags |= HIT_FLAG_BOUND;
}

/** Recomputes the collision object name after its bound map object moved (only if it was bound by hitBindMapObj). */
void hitBindUpdate(const char* name) {
    HitEntry* parent;
    HitEntry* hit;
    Mtx mtx;

    hit = hitNameToPtr(name);
    if (hit == NULL) {
        mapErrorEntry(1, name);
        return;
    }
    if (hit->flags & HIT_FLAG_BOUND) {
        parent = hit->parent;
        if (parent != NULL) {
            hitReCalcMatrix(hit, parent->worldMtx);
            return;
        }
        PSMTXScale(mtx, 10.0f, 10.0f, 10.0f);
        hitReCalcMatrix(hit, mtx);
    }
}
/*
// Counts the triangles in hit's map meshes (the size of its triangle list). Unused and stripped from the game; kept
// here as a reference.
s32 hitGetEntNum(HitEntry* hit) {
    s32 numVectors;
    s32 i, j;

    numVectors = 0;
    for (i = 0; i < hit->joint->partCount; i++) {
        MapFileMesh* mesh = hit->joint->parts[i].mesh;
        if (mesh == NULL) {
            continue;
        }

        if (!mesh->isPackedDisplay) {
            DisplayList* dls = (DisplayList*)mesh->displayLists;
            for (j = 0; j < mesh->displayListCount; j++) {
                numVectors += *(u16*)((u8*)dls[j].offset + 1) - 2;
            }
        } else {
            PackedDisplayList* dls = (PackedDisplayList*)mesh->displayLists;
            for (j = 0; j < mesh->displayListCount; j++) {
                numVectors += *(u16*)((u8*)dls[j].offset + 1) - 2;
            }
        }
    }

    return numVectors;
}
*/

// FAKE: stand-in for a function the linker stripped (all versions, the demo included); codegen runs bottom-up, so its
// 0.0f and 0.1f open the .sdata2 pool. It is dead-stripped at link and emits nothing in the DOL.
void hitStrippedPool(f32* f) {
    f[0] = 0.0f;
    f[1] = 0.1f;
}
