/* GameCube-identical single-precision sine and cosine (docs/archive/PORT_3DS_SINCOS.md).
 * gc_sinf(x) == (float)sin((double)x) and gc_cosf(x) == (float)cos((double)x) of the GameCube's MSL, for every
 * float x (NaN payloads aside), with no double operation except on a rare slow path (about 1 call in 10^5). */
#ifndef GC_SINCOSF_H
#define GC_SINCOSF_H

float gc_sinf(float x);
float gc_cosf(float x);
void gc_sincosf(float x, float* s, float* c); /* one reduction for both */

#endif
