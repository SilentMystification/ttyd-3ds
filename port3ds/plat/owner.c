/* Thread ownership checks, see include/plat/owner.h. */
#include <3ds.h>
#include <string.h>

#include "plat/owner.h"
#include "plat/plat.h"

int plat_owner_on;

#define NAMES 24
static struct {
    uint32_t tls;
    char name[12];
} s_names[NAMES];
static uint32_t s_nnames, s_foreign;

static inline uint32_t self_tls(void) { return (uint32_t)getThreadLocalStorage(); }

void plat_owner_name_self(const char* name) {
    uint32_t me = self_tls();
    uint32_t i = __atomic_fetch_add(&s_nnames, 1u, __ATOMIC_RELAXED);
    if (i >= NAMES) {
        return;
    }
    strncpy(s_names[i].name, name ? name : "?", sizeof(s_names[i].name) - 1);
    __atomic_store_n(&s_names[i].tls, me, __ATOMIC_RELEASE);
}

static const char* name_of(uint32_t tls) {
    uint32_t n = __atomic_load_n(&s_nnames, __ATOMIC_RELAXED);
    for (uint32_t i = 0; i < NAMES && i < n; i++) {
        if (__atomic_load_n(&s_names[i].tls, __ATOMIC_ACQUIRE) == tls) {
            return s_names[i].name;
        }
    }
    return "?";
}

void plat_owner_init(void) {
    static int s_done;
    if (s_done) {
        return;
    }
    s_done = 1;
    plat_owner_on = plat_debug() && plat_switch_int("gxowner", 0) > 0;
    if (plat_owner_on) {
        plat_owner_name_self("game");
        PLOG_I("gxowner=1: each GPU-word site logs its owner thread at its first call, and once more on a foreign thread");
    }
}

uint32_t plat_owner_foreign(void) { return __atomic_load_n(&s_foreign, __ATOMIC_RELAXED); }

void plat_owner_hit(PlatOwnerSite* s, const char* site) {
    uint32_t me = self_tls();
    uint32_t own = __atomic_load_n(&s->tls, __ATOMIC_ACQUIRE);
    if (own == me) {
        return;
    }
    if (own == 0) {
        uint32_t z = 0;
        if (__atomic_compare_exchange_n(&s->tls, &z, me, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            PLOG_I("gxowner: %s owner thread %s", site, name_of(me));
            return;
        }
        own = z;
        if (own == me) {
            return;
        }
    }
    __atomic_fetch_add(&s_foreign, 1u, __ATOMIC_RELAXED);
    if (!__atomic_exchange_n(&s->logged, 1u, __ATOMIC_RELAXED)) {
        PLOG_W("gxowner: VIOLATION %s: owner thread %s, called from %s", site, name_of(own), name_of(me));
    }
}
