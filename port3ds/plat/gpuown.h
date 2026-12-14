/* GPU ownership: the one state that says whether this process holds the GPU (docs/archive/PORT_3DS_EXIT_ROOTCAUSE.md 10).
 * OWNED: the app runs in the foreground with the GSP GPU right. RELEASED: suspended (HOME Menu, an applet, the power
 * menu). SLEEPING: the lid is closed (the GPU may be powered down). CLOSED: the exit gave the GPU back (gfxExit).
 * No hang detector, deadline or exit budget counts time that is not owned (owned_ms), and no GPU reset or GPU wait
 * runs unless the state is OWNED (gpuown_can_reset). */
#ifndef PLAT_GPUOWN_H
#define PLAT_GPUOWN_H

#include <stdint.h>

typedef enum { GPUOWN_OWNED = 0, GPUOWN_RELEASED, GPUOWN_SLEEPING, GPUOWN_CLOSED } GpuOwnState;

void gpuown_init(void);              /* registers the APT hook; once, early (before C3D_Init if it can) */
GpuOwnState gpuown_state(void);      /* the hook's state, corrected by the live APT status */
const char* gpuown_name(GpuOwnState s);
/* 1 only when this process holds the GPU right now: state OWNED, the app is active, and GSP says it has the right.
 * The guard of every GPU reset and of every exit wait that needs the GPU. */
int gpuown_can_reset(void);
/* Milliseconds of owned time: a clock that does not advance while the state is not OWNED. Wraps at 2^32. Any thread,
 * no lock (a polled clock: it folds the time since the last call). */
uint32_t gpuown_owned_ms(void);
void gpuown_close(void);             /* the exit gave the GPU back */
void gpuown_test_away(int on);       /* test only (hangtest=home): behave as APTHOOK_ONSUSPEND / ONRESTORE */

#endif
