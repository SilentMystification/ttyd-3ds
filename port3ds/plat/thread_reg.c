/* Thread registry: every thread this process creates through threadCreate (the linker wraps it, see sdio.c), with a
 * name and an "ended" flag, so the exit path can say which threads did not end (console 2026-12-03: a relaunch that
 * left threads running used up the APPLICATION thread limit, 0xC860180C, for the next run).
 *
 * A thread is "ended" when its entry function returned or it called plat_threadreg_ending (the threads that leave
 * through threadExit). The table never holds a Thread pointer: owners free those. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <3ds.h>

#include "plat_internal.h"

#define REG_MAX 64

typedef struct {
    ThreadFunc entry;
    char name[16];
    volatile int ended;
    volatile int ignored; /* created before plat_threadreg_baseline: libctru's own (APT) and the like */
} RegEntry;

static RegEntry s_reg[REG_MAX];
static volatile uint32_t s_reg_n;
static __thread int s_reg_self = -1; /* this thread's slot */

/* Called by the threadCreate wrap (sdio.c) before the real create; returns the slot, or -1 when the table is full. */
int plat_threadreg_add(ThreadFunc entry) {
    uint32_t i = __atomic_fetch_add(&s_reg_n, 1u, __ATOMIC_ACQ_REL);
    if (i >= REG_MAX) {
        return -1;
    }
    s_reg[i].entry = entry;
    s_reg[i].name[0] = 0;
    s_reg[i].ended = 0;
    s_reg[i].ignored = 0;
    return (int)i;
}

void plat_threadreg_begin(int slot) { s_reg_self = slot; }

void plat_threadreg_end(int slot) {
    if (slot >= 0 && slot < REG_MAX) {
        __atomic_store_n(&s_reg[slot].ended, 1, __ATOMIC_RELEASE);
    }
}

void plat_threadreg_name_self(const char* name) {
    int i = s_reg_self;
    if (i >= 0 && i < REG_MAX) {
        strncpy(s_reg[i].name, name ? name : "?", sizeof(s_reg[i].name) - 1);
    }
}

const char* plat_thread_name_self(void) {
    int i = s_reg_self;
    if (i >= 0 && i < REG_MAX && s_reg[i].name[0] != '\0') {
        return s_reg[i].name;
    }
    return "?";
}

/* For a thread that ends without returning from its entry function (threadExit). */
void plat_threadreg_ending(void) { plat_threadreg_end(s_reg_self); }

/* After boot's own and libctru's early threads: later ones are the game's. */
void plat_threadreg_baseline(void) {
    uint32_t n = __atomic_load_n(&s_reg_n, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n && i < REG_MAX; i++) {
        s_reg[i].ignored = 1;
    }
}

/* Weak hook of ctr-devkit's own threads (libs/ctr-devkit/include/ctrdk/threadname.h). */
void ctrdk_thread_name_self(const char* name) { plat_threadreg_name_self(name); }

/* Exit path, after every stop: one line. Threads that did not end are listed (the calling thread is not counted). */
void plat_threadreg_report(const char* why) {
    char list[200];
    list[0] = 0;
    int len = 0, total = 0, alive = 0;
    uint32_t n = __atomic_load_n(&s_reg_n, __ATOMIC_ACQUIRE);
    if (n > REG_MAX) {
        n = REG_MAX;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (s_reg[i].ignored) {
            continue;
        }
        total++;
        if (__atomic_load_n(&s_reg[i].ended, __ATOMIC_ACQUIRE) || (int)i == s_reg_self) {
            continue;
        }
        alive++;
        if (len < (int)sizeof(list) - 32) {
            if (s_reg[i].name[0]) {
                len += snprintf(list + len, sizeof(list) - (size_t)len, " %s", s_reg[i].name);
            } else {
                len += snprintf(list + len, sizeof(list) - (size_t)len, " fn@%08lx", (unsigned long)(uintptr_t)s_reg[i].entry);
            }
        }
    }
    if (alive == 0) {
        PLOG_I("exit (%s): all %d game threads ended%s", why, total, s_reg_n > REG_MAX ? " (table full: more were made)" : "");
    } else {
        PLOG_W("exit (%s): %d of %d threads did NOT end:%s", why, alive, total, list);
    }
}
