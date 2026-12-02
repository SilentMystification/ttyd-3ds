/* Core 2 split: the conversion worker (switch c2par, TEMPORARY; docs/PORT_3DS_60FPS_PATH.md "Core 2 split (2026-12-03)").
 *
 * The decode thread (gxback, core 2) does the whole words side in program order. The one stage that is a pure function of
 * data it already holds is the vertex conversion of a baked mesh (gx_imm_convert_plan16: u16 tuples, array bases, plan
 * steps; bytes into a stream chunk nobody reads before the record is handed to the GPU). With c2par=1 the decode thread
 * binds the plan, copies its steps into a job and goes on; a worker (core c2parcore, default 1) writes the bytes.
 * c2par=2 (Debug) also converts inline into a scratch buffer and the worker compares the two: `bad` must stay 0.
 *
 * Rules that keep the output the same as one thread's:
 *  - the destination is where the inline path writes it (gx_vsh_imm_dst, taken by the decode thread in program order);
 *  - a job reads the ring entry (the tuples, the array copies of the span records): the ring read index the game side
 *    sees (s_rd_pub) is held at the oldest unfinished job's event (gx_c2par_floor), so the game cannot write over it;
 *    the worker republishes when it finishes (gx_split_rd_changed);
 *  - the barrier (plat_gpu_set_stream_barrier) runs before a record is handed over and before a full dirty list is
 *    flushed: every job queued so far is finished, so no cache line of a chunk is written after its flush;
 *  - a full queue, a plan with too many steps, a small mesh: converted inline (the same code, gx_conv16_job_run).
 * Needs gxsplit=1 (the decode thread); otherwise c2par is ignored. No locks: one producer (the decode thread), one
 * consumer, sequentially consistent indices. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gx_internal.h"
#include "plat/gpu.h"
#include "plat/plat.h"
#include "plat/thread.h"

int gx_c2par;

#define QN 256u
static u32 s_minv = 4u; /* fewer vertices (switch c2parmin): the hand-off costs more than the conversion */

typedef struct {
    GxConvJob j;
    u32 ev;   /* the ring position of the event the job reads */
    u32 vbytes;
    u8* ref;  /* c2par=2: the inline conversion */
    u32 refcap;
} QJob;

static QJob* s_q;
static u32 s_tail, s_head; /* tail: the decode thread; head: the worker. monotonic */
static u32 s_slp;
static PlatEvent* s_ev;
static u32 s_spin = 8192;
static u32 s_cnt_jobs, s_cnt_full, s_cnt_small, s_cnt_checks, s_cnt_bad;
static u64 s_t_busy, s_t_wait;

static inline u32 ld(const u32* p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
static inline void st(u32* p, u32 v) { __atomic_store_n(p, v, __ATOMIC_SEQ_CST); }
static inline int reached(u32 a, u32 pos) { return (s32)(a - pos) >= 0; }

/* The lowest ring position the finished jobs still need: `dec` (the decode thread's read index) or the oldest unfinished
 * job's event, whichever comes first. Any thread. */
u32 gx_c2par_floor(u32 dec) {
    for (;;) {
        const u32 h = ld(&s_head);
        if (h == ld(&s_tail)) {
            return dec;
        }
        const u32 ev = s_q[h & (QN - 1u)].ev;
        if (ld(&s_head) != h) {
            continue; /* the slot may have moved on */
        }
        return reached(dec, ev) ? ev : dec;
    }
}

int gx_c2par_conv16(void* plan, const u16* t, u32 n, u8* out, u8 attr_slot[8]) {
    if (gx_c2par == 0) {
        return 0;
    }
    if (n < s_minv) {
        s_cnt_small++;
        return 0;
    }
    const u32 tl = s_tail;
    if (tl - ld(&s_head) >= QN) {
        s_cnt_full++;
        return 0;
    }
    QJob* q = &s_q[tl & (QN - 1u)];
    if (!gx_imm_conv16_job(plan, t, n, out, attr_slot, &q->j)) {
        return 0;
    }
    q->ev = gx_split_dec_pos();
    q->vbytes = 0;
    if (gx_c2par == 2) {
        const u32 bytes = n * q->j.stride;
        if (q->refcap < bytes) {
            free(q->ref);
            q->ref = malloc(bytes);
            q->refcap = q->ref != NULL ? bytes : 0;
        }
        if (q->ref != NULL) {
            GxConvJob c = q->j;
            c.out = q->ref;
            gx_conv16_job_run(&c);
            q->vbytes = bytes;
        }
    }
    s_cnt_jobs++;
    st(&s_tail, tl + 1u);
    if (ld(&s_slp) && __atomic_exchange_n(&s_slp, 0, __ATOMIC_SEQ_CST)) {
        plat_event_signal(s_ev);
    }
    return 1;
}

/* Every job queued before the call is finished. Any thread. */
void gx_c2par_barrier(void) {
    const u32 t = ld(&s_tail);
    if (reached(ld(&s_head), t)) {
        return;
    }
    const u64 t0 = plat_ticks();
    u32 k = 0, stuck = 0;
    while (!reached(ld(&s_head), t)) {
        if (++k < 4096u) {
            continue;
        }
        plat_thread_yield();
        if (k > 4096u + 200000u) {
            k = 4096u;
            if (++stuck >= 60) {
                plat_fatal("c2par: the conversion worker is stuck (head %lu, wanted %lu)", (unsigned long)ld(&s_head),
                           (unsigned long)t);
            }
            plat_thread_sleep_ns(1000000);
        }
    }
    s_t_wait += plat_ticks() - t0;
}

static void worker_main(void* arg) {
    (void)arg;
    for (;;) {
        const u32 h = ld(&s_head);
        if (h != ld(&s_tail)) {
            const u64 t0 = plat_ticks();
            QJob* q = &s_q[h & (QN - 1u)];
            gx_conv16_job_run(&q->j);
            if (q->vbytes != 0) {
                s_cnt_checks++;
                if (memcmp(q->ref, q->j.out, q->vbytes) != 0 && s_cnt_bad++ < 8) {
                    PLOG_E("c2par verify: the worker's conversion differs from the inline one (%lu vertices)",
                           (unsigned long)q->j.n);
                }
            }
            st(&s_head, h + 1u);
            if (h + 1u == ld(&s_tail) || ((h + 1u) & 7u) == 0) {
                gx_split_rd_changed(); /* the ring up to the next job's event may be written again */
            }
            s_t_busy += plat_ticks() - t0;
            continue;
        }
        gx_split_rd_changed();
        u32 k = 0;
        while (h == ld(&s_tail) && ++k < s_spin) {
        }
        if (h != ld(&s_tail)) {
            continue;
        }
        st(&s_slp, 1);
        if (h != ld(&s_tail)) {
            st(&s_slp, 0);
            continue;
        }
        while (!plat_event_wait_timeout(s_ev, 200000000LL) && h == ld(&s_tail)) {
        }
        st(&s_slp, 0);
    }
}

/* gx_split_ring_init, with the decode thread running. */
void gx_c2par_init(void) {
    gx_c2par = 0;
    int m = plat_switch_int("c2par", 0);
    if (m != 1 && m != 2) {
        return;
    }
    if (m == 2 && !plat_debug()) {
        m = 1;
    }
    s_minv = (u32)plat_switch_int("c2parmin", (int)s_minv);
    s_spin = (u32)plat_switch_int("c2parspin", (int)s_spin);
    s_q = calloc(QN, sizeof(QJob));
    s_ev = plat_event_create();
    const int core = plat_switch_int("c2parcore", 1);
    PlatThread* t = s_q != NULL && s_ev != NULL ? plat_thread_create(worker_main, NULL, 32 * 1024,
                                                                      plat_switch_int("c2parprio", 0x2D), core, "c2par")
                                                : NULL;
    if (t == NULL) {
        PLOG_W("c2par=%d ignored: no worker thread on core %d", m, core);
        return;
    }
    gx_c2par = m;
    plat_gpu_set_stream_barrier(gx_c2par_barrier);
    PLOG_I("c2par=%d: nanim vertex conversion on core %d (job queue %lu, from %lu vertices)%s", m, core, (unsigned long)QN,
           (unsigned long)s_minv, m == 2 ? ", verified against the inline conversion" : "");
}

/* The fields the `gxthread   split frame` line gets: per frame jobs, worker busy us, barrier wait us (decode thread), full
 * queue and small meshes inline; the verify counts when on. */
void gx_c2par_stats(u32 frames, char* out, u32 cap) {
    out[0] = 0;
    if (gx_c2par == 0 || frames == 0) {
        return;
    }
    const u32 us = PLAT_TICKS_PER_SEC / 1000000u;
    snprintf(out, cap, " c2jobs %lu c2bad %lu c2chk %lu c2busy %lu c2wait %lu c2full %lu c2small %lu",
             (unsigned long)(s_cnt_jobs / frames), (unsigned long)s_cnt_bad, (unsigned long)s_cnt_checks,
             (unsigned long)((u32)(s_t_busy / us) / frames), (unsigned long)((u32)(s_t_wait / us) / frames),
             (unsigned long)(s_cnt_full / frames), (unsigned long)(s_cnt_small / frames));
    s_cnt_jobs = s_cnt_full = s_cnt_small = 0;
    s_t_busy = s_t_wait = 0;
}
