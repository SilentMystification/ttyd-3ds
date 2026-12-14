/* Fast sin and cos of one float angle (port3ds/game/port_sincosf.c; docs/archive/PORT_3DS_SINCOS.md).
 * Not GameCube-identical: max 2 ulp for |x| <= 65536 (exhaustive host test), newlib sinf/cosf beyond. */
#ifndef PLAT_PORT_SINCOSF_H
#define PLAT_PORT_SINCOSF_H

#ifdef __cplusplus
extern "C" {
#endif

void port_sincosf(float x, float* s, float* c);

#ifdef __cplusplus
}
#endif

#endif
