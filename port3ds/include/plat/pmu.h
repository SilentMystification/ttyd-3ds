/* ARM11 performance counters per frame (plat/pmu.c over ctr-devkit perf).
 *
 * Switch pmu=N logs every N frames, per measured thread (and so per core):
 * cycles and two event counters per frame, plus the SCU's external reads and
 * writes for the game thread. pmuev=<a>,<b> picks the two events (names:
 * drmiss imiss stall_dep stall_ibuf brmiss ext stall_lsu dwmiss tlbmiss
 * devict inst ...); the default pmuev=rotate takes the next pair each log
 * interval. In Azahar (no PMU) the log says "pmu: not available" once and
 * every call is a no-op. */
#ifndef PLAT_PMU_H
#define PLAT_PMU_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    PLAT_PMU_GAME = 0,    /* the game thread, frame to frame (plat_pmu_frame) */
    PLAT_PMU_RENDER,      /* the render thread replaying a record */
    PLAT_PMU_DECODE,      /* the gxback decode thread (core 2), one span per wake (gx_split.c) */
    PLAT_PMU_SLOTS
};


/* The calling core's counters, for a profiler on one thread (gx_split.c gxbprof2: one read per stage change). */
typedef struct {
    uint32_t cyc, e0, e1; /* cycles and the two events (32 bits: use differences) */
    uint32_t gen;         /* changes with the events: differences across a change mean nothing */
    int ev0, ev1;         /* the event numbers that were programmed at the read */
    int valid;
} PlatPmuCore;

#ifdef TTYD_RETAIL
/* The TTYD_RETAIL build: no counters, every hook compiles out (plat/pmu.c is empty). */
static inline int plat_pmu_on(void) { return 0; }
static inline void plat_pmu_begin(int slot) { (void)slot; }
static inline void plat_pmu_end(int slot) { (void)slot; }
static inline void plat_pmu_frame(void) {}
static inline int plat_pmu_core_open(int* external) { (void)external; return 0; }
static inline void plat_pmu_core_read(PlatPmuCore* o) { o->valid = 0; }
static inline void plat_pmu_core_names(const char** a, const char** b) { *a = *b = "-"; }
static inline const char* plat_pmu_core_backend(void) { return "none"; }
static inline const char* plat_pmu_event_name(int ev) { (void)ev; return "-"; }
static inline int plat_pmu_prof_open(const char* evswitch, const char** n0, const char** n1) { (void)evswitch; *n0 = *n1 = "-"; return 0; }
static inline int plat_pmu_prof_read(uint32_t v[3]) { v[0] = v[1] = v[2] = 0; return 0; }
#else
int plat_pmu_on(void);
/* Brackets a span on one slot; every slot belongs to one thread. */
void plat_pmu_begin(int slot);
void plat_pmu_end(int slot);
/* The game thread, once per frame: closes the GAME slot's frame and logs
 * every N frames. */
void plat_pmu_frame(void);
/* 1: the counters can be read on this core. *external is set when pmu=N owns them (read only);
 * under gxbprof2 the events are fixed for the whole run: gxbprof2ev=a,b (default drmiss,imiss), never rotated;
 * otherwise this opens them on the calling thread's core (the call into the kernel may fail: 0, nothing else happens). */
int plat_pmu_core_open(int* external);
void plat_pmu_core_read(PlatPmuCore* o);
void plat_pmu_core_names(const char** a, const char** b);
const char* plat_pmu_core_backend(void);
const char* plat_pmu_event_name(int ev); /* "inst", "drmiss" ... */
/* A profiler on one thread that reads very often (gameprof, game.c core 0): opens the counters on the CALLING thread's
 * core with the pair named by switch evswitch ("a,b"; default drmiss,imiss), never rotated. 0: not available, or pmu=N
 * is on (it owns the events). plat_pmu_prof_read: CCNT, event 0, event 1 of that core (32 bits: use differences) with
 * the lean ctrdk read (one SVC with the backdoor, three with the SVC backend); returns 1 when valid. */
int plat_pmu_prof_open(const char* evswitch, const char** n0, const char** n1);
int plat_pmu_prof_read(uint32_t v[3]);
#endif

#ifdef __cplusplus
}
#endif

#endif
