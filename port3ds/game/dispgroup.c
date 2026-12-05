/* Switch dispgroup (Debug mode, TEMPORARY A/B; docs/PORT_3DS_SWITCHES.md, docs/PORT_3DS_ICACHE_CORE0.md section 6.1).
 *
 * dispSort sorts the frame's draw requests by order (offset of the render mode and depth). Inside the opaque band of
 * the 3D camera (render modes 0 and 1) the objects of all types mix, so the map, NPC and pose callbacks evict each
 * other's code from the 16 KB I-cache. dispgroup=1 regroups after the sort: in each run of consecutive opaque camera-4
 * entries whose callbacks are known (map object/group, NPC, Mario, party, mobj), the entries are stably partitioned by
 * type class, the class of the first entry first. Order inside one class stays as sorted (so the z order, the
 * depth-bias layers of the map and the per-NPC mode 0 -> 1 order stay as they are). An entry that is not in a known class,
 * has another render mode (translucent, shadow, capture, no depth) or belongs to another camera ends the run and stays in
 * place. Only the draw order changes, not the game state.
 *
 * dispgroup=2 only counts (no reordering): the baseline for the counters.
 * Counter: every 120 dispSort calls one line "[DISPGROUP] ...": per frame, the number of changes of the callback function
 * between neighbouring camera-4 entries (all modes) before and after the regrouping, the number of changes of the type
 * class inside the opaque runs, the entries moved and the runs regrouped. */
#include "driver/dispdrv.h"
#include "plat/plat.h"
#include "port3ds/gamepar.h"

extern s32 entry_n;
extern DispEntry** pSortWork;

#define DG_EVERY 120
#define DG_MAX 1024

static int s_mode = -1; /* -1 unread, 0 off, 1 group, 2 count only */
static u32 s_frames, s_cb_before, s_cb_after, s_cl_before, s_cl_after, s_moved, s_runs;

static int classify(const DispEntry* e) {
    if (e->renderMode > 1) {
        return 0;
    }
    const void* cb = (const void*)e->callback;
    if (port_dispcls_map(cb)) {
        return 1;
    }
    if (port_dispcls_npc(cb) || port_dispcls_mario(cb) || port_dispcls_party(cb) || port_dispcls_mobj(cb)) {
        return 2;
    }
    return 0;
}

/* function switches over the camera-4 entries (all modes), class switches inside the opaque runs */
static void count(u32* cb_sw, u32* cl_sw) {
    const void* prev = NULL;
    int pcls = 0;
    u32 a = 0, b = 0;
    for (s32 i = 0; i < entry_n; i++) {
        const DispEntry* e = pSortWork[i];
        if (e->cameraId != 4) {
            continue;
        }
        if (prev != NULL && prev != (const void*)e->callback) {
            a++;
        }
        const int c = classify(e);
        if (c != 0 && pcls != 0 && c != pcls) {
            b++;
        }
        prev = (const void*)e->callback;
        pcls = c;
    }
    *cb_sw += a;
    *cl_sw += b;
}


/* dispgroup=3 verify. Proof that the regroup keeps every order that matters: it only swaps entries of different
 * classes inside a run, so (a) the entries of class 0 (shadow, translucent, capture, other, no run) stay at their
 * positions, (b) the class-1 entries (map) keep their relative order, (c) the class-2 entries (NPC, pose) keep their
 * relative order (so the per-NPC mode 0 -> 1 -> 2 order and the z order inside a type stay), (d) the set of entries is
 * the same, (e) entries of other cameras do not move. verify_save copies the sorted list; verify_check compares.
 * A pose and a map callback may swap; that is the intended change (docs/PORT_3DS_ICACHE_CORE0.md section 6.1, rule 3). */
static DispEntry* s_orig[1024];
static s32 s_orig_n;
static u32 s_ver_bad, s_ver_frames;

static void verify_save(void) {
    s_orig_n = entry_n < 1024 ? entry_n : 1024;
    for (s32 i = 0; i < s_orig_n; i++) {
        s_orig[i] = pSortWork[i];
    }
}

static void verify_check(void) {
    if (entry_n != s_orig_n) {
        s_ver_bad++; /* list longer than the buffer: not checked */
    }
    u32 sum_o = 0, sum_n = 0;
    for (s32 i = 0; i < s_orig_n; i++) {
        const DispEntry* o = s_orig[i];
        const DispEntry* n = pSortWork[i];
        sum_o += (u32)(uintptr_t)o;
        sum_n += (u32)(uintptr_t)n;
        const int co = o->cameraId == 4 ? classify(o) : 0;
        const int cn = n->cameraId == 4 ? classify(n) : 0;
        if (co == 0 && o != n) {
            s_ver_bad++; /* (a), (e): a class-0 or other-camera entry moved */
        }
        if (cn == 0 && o != n) {
            s_ver_bad++;
        }
    }
    if (sum_o != sum_n) {
        s_ver_bad++; /* (d) */
    }
    for (int c = 1; c <= 2; c++) { /* (b), (c): same class, same relative order */
        s32 j = 0;
        for (s32 i = 0; i < s_orig_n; i++) {
            const DispEntry* o = s_orig[i];
            if (o->cameraId != 4 || classify(o) != c) {
                continue;
            }
            while (j < s_orig_n && !(pSortWork[j]->cameraId == 4 && classify(pSortWork[j]) == c)) {
                j++;
            }
            if (j >= s_orig_n || pSortWork[j] != o) {
                s_ver_bad++;
                break;
            }
            j++;
        }
    }
    if (++s_ver_frames >= DG_EVERY) {
        PLOG_I("[DISPGROUP] verify: %lu frames checked, %lu violations", (unsigned long)s_ver_frames,
               (unsigned long)s_ver_bad);
        s_ver_frames = 0;
        s_ver_bad = 0;
    }
}

/* switch dispfast (TEMPORARY A/B; see gx_state.c gx_disp_same): 0 off, 1 skip the setter block when it is a no-op,
 * 2 verify: run the setters always and count the cases where "skip" was wrong (version or dirty bits moved). */
static int s_fast = -1;
static u32 s_fast_calls, s_fast_hits, s_fast_bad;

int port_dispfast_mode(void) {
    if (s_fast < 0) {
        s_fast = plat_debug() ? plat_switch_int("dispfast", 0) : 0;
        if (s_fast > 2 || s_fast < 0) {
            s_fast = 0;
        }
        if (s_fast) {
            PLOG_I("[DISPFAST] on: mode %d (1 skip, 2 verify)", s_fast);
        }
    }
    return s_fast;
}

/* dispDraw calls this per entry in modes 1 and 2 with the verdict of gx_disp_same (`hit`) and the stamps before and
 * after the real setters (mode 2 only; `after` NULL in mode 1 counts only). */
void port_dispfast_note(int hit, const unsigned int* before, const unsigned int* after) {
    s_fast_calls++;
    s_fast_hits += (u32)hit;
    if (hit && before != NULL && after != NULL && (before[0] != after[0] || before[1] != after[1])) {
        s_fast_bad++;
    }
    if (s_fast_calls >= 20000) {
        PLOG_I("[DISPFAST] %lu entries, setter block skipped %lu (%lu%%), verify violations %lu", (unsigned long)s_fast_calls,
               (unsigned long)s_fast_hits, (unsigned long)(s_fast_hits * 100u / s_fast_calls), (unsigned long)s_fast_bad);
        s_fast_calls = s_fast_hits = s_fast_bad = 0;
    }
}

void port_disp_group(void) {
    if (s_mode < 0) {
        s_mode = plat_debug() ? plat_switch_int("dispgroup", 0) : 0;
        if (s_mode > 3 || s_mode < 0) {
            s_mode = 0;
        }
        if (s_mode) {
            PLOG_I("[DISPGROUP] on: mode %d (1 regroup, 2 count only, 3 regroup + verify)", s_mode);
        }
    }
    if (s_mode == 0) {
        return;
    }
    count(&s_cb_before, &s_cl_before);
    if (s_mode == 3) {
        verify_save();
    }
    if (s_mode == 1 || s_mode == 3) {
        static DispEntry* tmp[DG_MAX];
        static s32 pos[DG_MAX];
        s32 n = 0;
        for (s32 i = 0; i < entry_n && n < DG_MAX; i++) {
            if (pSortWork[i]->cameraId == 4) {
                pos[n++] = i;
            }
        }
        s32 k = 0;
        while (k < n) {
            if (classify(pSortWork[pos[k]]) == 0) {
                k++;
                continue;
            }
            s32 e = k;
            while (e < n && classify(pSortWork[pos[e]]) != 0) {
                e++;
            }
            if (e - k >= 2) {
                const int first = classify(pSortWork[pos[k]]);
                s32 m = 0;
                for (s32 j = k; j < e; j++) { /* the class of the first entry first, then the other one */
                    if (classify(pSortWork[pos[j]]) == first) {
                        tmp[m++] = pSortWork[pos[j]];
                    }
                }
                for (s32 j = k; j < e; j++) {
                    if (classify(pSortWork[pos[j]]) != first) {
                        tmp[m++] = pSortWork[pos[j]];
                    }
                }
                for (s32 j = 0; j < m; j++) {
                    if (pSortWork[pos[k + j]] != tmp[j]) {
                        s_moved++;
                    }
                    pSortWork[pos[k + j]] = tmp[j];
                }
                s_runs++;
            }
            k = e;
        }
    }
    count(&s_cb_after, &s_cl_after);
    if (s_mode == 3) {
        verify_check();
    }
    if (++s_frames >= DG_EVERY) {
        const u32 f = s_frames;
        PLOG_I("[DISPGROUP] %lu frames, per frame (camera 4): callback-function switches before %lu.%02lu after %lu.%02lu, "
               "type-class switches in opaque runs before %lu.%02lu after %lu.%02lu, entries moved %lu, runs regrouped %lu",
               (unsigned long)f, (unsigned long)(s_cb_before / f), (unsigned long)(s_cb_before * 100u / f % 100u),
               (unsigned long)(s_cb_after / f), (unsigned long)(s_cb_after * 100u / f % 100u),
               (unsigned long)(s_cl_before / f), (unsigned long)(s_cl_before * 100u / f % 100u),
               (unsigned long)(s_cl_after / f), (unsigned long)(s_cl_after * 100u / f % 100u),
               (unsigned long)(s_moved / f), (unsigned long)(s_runs / f));
        s_frames = s_cb_before = s_cb_after = s_cl_before = s_cl_after = s_moved = s_runs = 0;
    }
}
