/* CPU bounds test of a model-space box against the view volume (game-agnostic, GX conventions).
 *
 * gx_cull_box_outside: 1 when the box (min..max, model space) lies entirely outside one plane of the volume that
 * `proj` (the GXGetProjectionv array: type, p1..p6) makes of the view-space points `mtx` * model (3x4, row major),
 * so a draw of anything inside the box puts no pixel on the screen. x_scale widens the left/right planes (the wide
 * resolution modes show x in [-x_scale, x_scale] of the game's clip space). Conservative: a NaN or a point exactly
 * on a plane is never outside. GC clip space: x, y in [-w, w], z in [-w, 0] (w = -z for a perspective projection).
 * Used by the Debug counter `cullstat` and by the side-plane cull (src/driver/mapdrv.c). */
#ifndef PORT3DS_GX_CULL_H
#define PORT3DS_GX_CULL_H

#include <math.h>

static inline unsigned gx_cull_box_outside(const float mtx[3][4], const float proj[7], const float bmin[3], const float bmax[3],
                                      float x_scale) {
    const int persp = proj[0] == 0.0f;
    const float inv_xs = 1.0f / x_scale;
    unsigned all = 0x3Fu; /* a plane stays set while every corner so far is outside it */
    for (int c = 0; c < 8; c++) {
        const float x = (c & 1) ? bmax[0] : bmin[0];
        const float y = (c & 2) ? bmax[1] : bmin[1];
        const float z = (c & 4) ? bmax[2] : bmin[2];
        const float vx = mtx[0][0] * x + mtx[0][1] * y + mtx[0][2] * z + mtx[0][3];
        const float vy = mtx[1][0] * x + mtx[1][1] * y + mtx[1][2] * z + mtx[1][3];
        const float vz = mtx[2][0] * x + mtx[2][1] * y + mtx[2][2] * z + mtx[2][3];
        float xc, yc, zc, wc;
        if (persp) {
            xc = proj[1] * vx + proj[2] * vz;
            yc = proj[3] * vy + proj[4] * vz;
            zc = proj[5] * vz + proj[6];
            wc = -vz;
        } else {
            xc = proj[1] * vx + proj[2];
            yc = proj[3] * vy + proj[4];
            zc = proj[5] * vz + proj[6];
            wc = 1.0f;
        }
        const float eps = 1e-4f * (fabsf(wc) + fabsf(xc) + fabsf(yc) + fabsf(zc) + 1.0f);
        unsigned out = 0;
        out |= (xc * inv_xs + wc < -eps) ? 0x01u : 0u; /* left */
        out |= (wc - xc * inv_xs < -eps) ? 0x02u : 0u; /* right */
        out |= (yc + wc < -eps) ? 0x04u : 0u;          /* bottom */
        out |= (wc - yc < -eps) ? 0x08u : 0u;          /* top */
        out |= (zc + wc < -eps) ? 0x10u : 0u;          /* near */
        out |= (-zc < -eps) ? 0x20u : 0u;              /* far */
        all &= out;
        if (all == 0) {
            return 0;
        }
    }
    return all;
}

#endif
