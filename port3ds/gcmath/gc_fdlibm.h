/* The GameCube's double sin/cos (MSL fdlibm with CodeWarrior's fused multiply-adds), bit for bit.
 * docs/archive/PORT_3DS_SINCOS.md. Slow (double operations, software fused multiply-add): the reference and the
 * rare-case path of gc_sincosf.c. */
#ifndef GC_FDLIBM_H
#define GC_FDLIBM_H

double gcm_sin(double x);
double gcm_cos(double x);
/* a*b+c rounded once (round to nearest even); exact for normal operands with a normal result */
double gcm_fma(double a, double b, double c);

#endif
