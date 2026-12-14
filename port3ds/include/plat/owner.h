/* Thread ownership checks (Debug mode only; switch gxowner=1, default 0; docs/archive/PORT_3DS_CORESPLIT.md "S3 audit").
 *
 * A site is a function that makes GPU words or writes memory the GPU reads. PLAT_OWNER("name") placed at its top
 * records the thread of the site's first call as its owner; a call from another thread is logged once per site.
 * Off (the default, and Debug mode off): one load and one branch per call. No locks, no system calls on the hot path
 * (the thread is told apart by its thread-local-storage address). */
#ifndef PLAT_OWNER_H
#define PLAT_OWNER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t tls;    /* owner: thread-local-storage address of the first caller; 0 until then */
    uint32_t logged; /* 1 once a foreign call was logged */
} PlatOwnerSite;

extern int plat_owner_on;
void plat_owner_init(void);                  /* reads gxowner (Debug mode only); the calling thread is named "game" */
void plat_owner_name_self(const char* name); /* names the calling thread for the log lines (every thread entry) */
void plat_owner_hit(PlatOwnerSite* s, const char* site);
uint32_t plat_owner_foreign(void); /* foreign-thread calls seen (logged or not) */

#define PLAT_OWNER(site)                          \
    do {                                          \
        if (__builtin_expect(plat_owner_on, 0)) { \
            static PlatOwnerSite s_own_;          \
            plat_owner_hit(&s_own_, (site));      \
        }                                         \
    } while (0)

#ifdef __cplusplus
}
#endif

#endif
