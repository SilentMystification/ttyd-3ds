/* Wide resolution modes (Options "Resolution": GC Wide, 3DS Wide; plat/options.h PLAT_OPT_RES_*): the game side.
 *
 * The GX layer (port3ds/game/gx/gx_state.c gx_wide_update) widens every perspective draw through a full-width viewport
 * Hor+: the same vertical field of view, plat_gpu_wide_pad() more EFB columns on each side (96 for TTYD's 608-wide EFB:
 * 800 columns, the 400x240 top screen filled). TTYD's 2D camera is a perspective one, so the HUD, menus and text
 * windows keep their GC places and size (the 4:3 layout centred, never stretched). The game's own matrices, its GX
 * getters and the bounding box keep the GC values, so everything the game computes stays the GC's.
 *
 * Game code calls these only where the picture needs to know the wider view (TARGET_PORT only):
 *  - render-only culling tests: accept the wider x range (port_wide_scale);
 *  - full-screen overlays drawn as a 4:3 quad (fades): widen the quad by port_wide_scale.
 * Logic-side visibility tests (they change game state) keep the GC numbers. */
#ifndef PORT3DS_WIDESCREEN_H
#define PORT3DS_WIDESCREEN_H

#include "plat/gpu.h"

/* The factor the visible x range grows by: 1 (4:3 modes) or (608 + 2 pad) / 608 (800 / 608 for TTYD). In clip space
 * of the game's projection the picture now spans x in [-scale, scale]. */
static inline float port_wide_scale(void) {
    const float pad = plat_gpu_wide_pad();
    return pad > 0.0f ? 1.0f + 2.0f * pad / 608.0f : 1.0f;
}

#endif
