/* GX state memos (switch npcmemo, docs/PORT_3DS_60FPS_PATH.md "NPC setter census"; port3ds/game/gx/gx_memo.c).
 *
 * A game function that makes a fixed run of GX setter calls from a few inputs (a "material") asks first:
 *
 *     u32 key[] = {every input the function reads};
 *     int m = gx_memo_enter(GXMEMO_TEV, key, n);
 *     if (m == GXMEMO_SKIP) return;      // the GX state holds what this key left: the calls would change nothing
 *     ...the calls...
 *     if (m == GXMEMO_RUN) gx_memo_leave(GXMEMO_TEV, key, n);
 *
 * Identity rule: SKIP is returned only when (a) the key equals the key of an earlier call, (b) the GX state words
 * that call wrote (the kind's region, compared byte by byte, not a version number) are in place now, and (c) no
 * recording of any kind is on (no display list, no gxthread record, no open primitive): the setters then apply to
 * `gx` at once, and a setter whose arguments equal the state it holds returns before it bumps a version or sets a
 * dirty class. So the skipped calls would have changed nothing. The key is the caller's duty: it must hold every
 * input the function reads (arguments and globals); a function that also reads a matrix or a changing global
 * on some branch does not call gx_memo_enter on that branch.
 *
 * npcmemo=2 (verify): never skips; remembers the state when a call would have been skipped, makes the calls, and
 * compares the whole GX state (bytes, version, dirty classes, matrix version) with it: a difference is counted
 * (gx_memo_log). GXMEMO_LAYOUT only: the vertex versions are bumped by the calls and not compared (state equal,
 * counters higher: caches keyed by them only see a change that did not happen). */
#ifndef PORT3DS_GXMEMO_H
#define PORT3DS_GXMEMO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    GXMEMO_TEV,      /* TEV stages 0..num_tev-1, texgen count, TEV stage count, indirect stage count */
    GXMEMO_CHAN,     /* channel count, channel controls, ambient colours, fog (the material colour is not written) */
    GXMEMO_CHAN_MAT, /* as GXMEMO_CHAN, and the material colours */
    GXMEMO_TEX,      /* key[0] = n textures: texture maps, texgens, texture matrices 0..n-1 and TLUT 0 */
    GXMEMO_LAYOUT,   /* key = {pos, nrm, clr, tex0, tex1, ...} arrays of an indexed 16-bit animation shape; no region */
    GXMEMO_KINDS
};
enum { GXMEMO_OFF = 0, GXMEMO_SKIP = 1, GXMEMO_RUN = 2 };
#define GXMEMO_KEY_MAX 64

int gx_memo_enter(int kind, const uint32_t* key, uint32_t n);
void gx_memo_live_set(int mode); /* the live change of the switch (0 or 1), game thread */
void gx_memo_leave(int kind, const uint32_t* key, uint32_t n);
int gx_memo_swap(int mode); /* nanimmat bakes (TEMPORARY): sets the mode, returns the old one */

#ifdef __cplusplus
}
#endif

#endif
