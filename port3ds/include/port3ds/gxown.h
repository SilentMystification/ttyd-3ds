/* Switch gxown=N (measuring, default 0): the GX attribution census, docs/archive/PORT_3DS_NATIVE_RENDER.md step 0.
 * Counts GX events per owner (the dispDraw callback running, else the GX call's return address) and logs
 * [GXOWN] lines every N frames (port3ds/game/gx/gx_own.c). Off: one load and branch per hook. */
#ifndef PORT3DS_GXOWN_H
#define PORT3DS_GXOWN_H

#ifdef __cplusplus
extern "C" {
#endif

extern int gx_own_on;
#ifdef TTYD_RETAIL
#define gx_own_on 0 /* the TTYD_RETAIL build: the hooks compile out (gx_own.c #undefs it to keep the variable) */
#endif

/* dispDraw (src/driver/dispdrv.c, TARGET_PORT), around one draw callback: enter returns 0 when the callback is
 * to be skipped (gxownskip, the ablation run); leave is called either way. */
int gx_own_enter(const void* callback);
void gx_own_leave(void);

#ifdef __cplusplus
}
#endif

#endif
