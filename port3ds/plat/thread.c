/* Thread primitives over libctru (see include/plat/thread.h). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat/thread.h"
#include "plat_internal.h"

struct PlatThread {
    Thread thread;
    void (*entry)(void* arg);
    void* arg;
    char name[16];
    uint32_t stack_bytes;
};

struct PlatEvent {
    LightEvent ev;
};

struct PlatMutex {
    RecursiveLock lock;
};

/* Only for the refusal's Result (see plat_thread_create). */
static u8 probe_stack[512] __attribute__((aligned(8)));
static void probe_entry(void* arg) {
    (void)arg;
    svcExitThread();
}

/* The Result of a refused threadCreate (libctru does not return it): the kernel is asked again
 * with a thread that exits at once. Same core and priority, so the same refusal comes back. */
Result plat_thread_refusal(int priority, int core) {
    Handle h = 0;
    Result pr = svcCreateThread(&h, probe_entry, 0, (u32*)(probe_stack + sizeof(probe_stack)), priority,
                                core < 0 ? -2 : core);
    if (R_SUCCEEDED(pr)) {
        svcCloseHandle(h);
    }
    return pr;
}

static void thread_trampoline(void* p) {
    PlatThread* t = p;
    plat_crash_install_thread();
    plat_thread_register(t->name, t->stack_bytes);
    t->entry(t->arg);
}

PlatThread* plat_thread_create(void (*entry)(void* arg), void* arg, uint32_t stack_bytes, int priority, int core,
                               const char* name) {
    PlatThread* t = calloc(1, sizeof(*t));
    if (t == NULL) {
        return NULL;
    }
    t->entry = entry;
    t->arg = arg;
    t->stack_bytes = (stack_bytes + 7u) & ~7u;
    strncpy(t->name, name ? name : "?", sizeof(t->name) - 1);
    if (priority < 0x18) {
        priority = 0x18;
    } else if (priority > 0x3F) {
        priority = 0x3F;
    }
    t->thread = threadCreate(thread_trampoline, t, (stack_bytes + 7u) & ~7u, priority, core < 0 ? -2 : core, false);
    /* 0xC860180C (kernel: out of resource) right after a relaunch: the APPLICATION resource limit counts threads of
     * every application process, and the previous run's threads may still be ending (console 2026-12-03: gxback and
     * game refused at boot after a devupdate restart). Wait for them, up to 5 s, instead of failing. */
    for (int i = 0; t->thread == NULL && i < 50; i++) {
        Result why = plat_thread_refusal(priority, core); /* 0: a resource freed meanwhile, try again at once */
        if (why != (Result)0xC860180C && R_FAILED(why)) {
            break; /* another refusal (core not allowed, bad priority): waiting does not help */
        }
        if (i == 0) {
            PLOG_W("thread %s: out of thread resources (a previous run still ending?): retrying up to 5 s", t->name);
        }
        svcSleepThread(100000000LL);
        t->thread = threadCreate(thread_trampoline, t, (stack_bytes + 7u) & ~7u, priority, core < 0 ? -2 : core, false);
    }
    if (t->thread == NULL) {
        Result pr = plat_thread_refusal(priority, core);
        PLOG_E("thread %s: refused (core %d, priority %#x, result %08lx)", t->name, core, priority,
               (unsigned long)pr);
        free(t);
        return NULL;
    }
    PLOG_D("thread %s: core %d priority %#x stack %lu", t->name, core, priority, (unsigned long)stack_bytes);
    return t;
}

/* Threads whose join timed out on the exit path. The exit joins them again after it closed the GPU (plat_exit_rejoin_left):
 * a thread that waited for a GPU fence the HOME Menu's suspend made unreachable ends as soon as the GPU is closed, and the
 * process must not end (and the kernel must not tear down core 2) while it still runs. */
#define MAX_LEFT 8
static PlatThread* s_left[MAX_LEFT];

/* Bounded: a thread stuck behind a hung service must not hold the exit. Past the time the thread is left
 * (its memory too: it may still run) and the caller goes on. Returns 1 when the thread ended. */
int plat_thread_join_ms(PlatThread* t, uint32_t ms) {
    if (t == NULL) {
        return 1;
    }
    ms = plat_exit_clamp_ms(ms); /* on the exit path a join never outlasts the state's budget */
    if (threadJoin(t->thread, (u64)ms * 1000000ULL) != 0) {
        PLOG_W("thread %s: did not end in %lu ms, left running", t->name, (unsigned long)ms);
        plat_exit_note_left_thread();
        for (int i = 0; i < MAX_LEFT; i++) {
            if (s_left[i] == NULL) {
                s_left[i] = t;
                break;
            }
        }
        return 0;
    }
    threadFree(t->thread);
    free(t);
    return 1;
}

void plat_thread_join(PlatThread* t) { plat_thread_join_ms(t, 10000); }

/* The names of the threads left by a join, for the exit record ("gxback card"); returns how many. */
int plat_exit_left_names(char* out, size_t cap) {
    int n = 0;
    size_t k = 0;
    if (cap > 0) {
        out[0] = '\0';
    }
    for (int i = 0; i < MAX_LEFT; i++) {
        if (s_left[i] != NULL) {
            n++;
            if (k + 1 < cap) {
                k += (size_t)snprintf(out + k, cap - k, "%s%s", k ? " " : "", s_left[i]->name);
            }
        }
    }
    return n;
}

/* Joins the left threads again, together at most ms (the GPU is closed now, so what waited for it ends). Returns how many
 * still run; their names are written to out. An ended thread is freed. */
int plat_exit_rejoin_left(uint32_t ms, char* out, size_t cap) {
    u64 t0 = svcGetSystemTick();
    int still = 0;
    size_t k = 0;
    if (cap > 0) {
        out[0] = '\0';
    }
    for (int i = 0; i < MAX_LEFT; i++) {
        PlatThread* t = s_left[i];
        if (t == NULL) {
            continue;
        }
        u32 used = (u32)((svcGetSystemTick() - t0) / (SYSCLOCK_ARM11 / 1000u));
        u64 left_ns = used >= ms ? 0 : (u64)(ms - used) * 1000000ULL;
        if (threadJoin(t->thread, left_ns) == 0) {
            threadFree(t->thread);
            free(t);
            s_left[i] = NULL;
        } else {
            still++;
            if (k + 1 < cap) {
                k += (size_t)snprintf(out + k, cap - k, "%s%s", k ? " " : "", t->name);
            }
        }
    }
    return still;
}

void plat_lock(PlatLock* l) { LightLock_Lock((LightLock*)&l->v); }
void plat_unlock(PlatLock* l) { LightLock_Unlock((LightLock*)&l->v); }

void plat_thread_yield(void) { svcSleepThread(0); }
void plat_thread_sleep_ns(int64_t ns) { svcSleepThread(ns); }
int plat_thread_core(void) { return svcGetProcessorID(); }

PlatEvent* plat_event_create(void) {
    PlatEvent* e = calloc(1, sizeof(*e));
    if (e != NULL) {
        LightEvent_Init(&e->ev, RESET_ONESHOT);
    }
    return e;
}

void plat_event_signal(PlatEvent* e) { LightEvent_Signal(&e->ev); }
void plat_event_wait(PlatEvent* e) { LightEvent_Wait(&e->ev); }
int plat_event_wait_timeout(PlatEvent* e, int64_t ns) { return LightEvent_WaitTimeout(&e->ev, ns) == 0; }

PlatMutex* plat_mutex_create(void) {
    PlatMutex* m = calloc(1, sizeof(*m));
    if (m != NULL) {
        RecursiveLock_Init(&m->lock);
    }
    return m;
}

void plat_mutex_lock(PlatMutex* m) { RecursiveLock_Lock(&m->lock); }
int plat_mutex_trylock(PlatMutex* m) { return RecursiveLock_TryLock(&m->lock) == 0; }
void plat_mutex_unlock(PlatMutex* m) { RecursiveLock_Unlock(&m->lock); }
