/* GX macro: a repeated draw of three passes as one event (switch gxmacro, TEMPORARY; docs/PORT_3DS_CORESPLIT.md, S11).
 *
 * The game draws the same shape many times with the same sequence of GX state calls and list calls (TTYD's cylinder
 * shadows: three passes of about ten setters and three or four list calls each). A macro is that sequence made
 * compact:
 *   - the constant state of each pass is a function of GX calls, baked once (gx_ret_bake_state) into a delta;
 *   - the inputs that change per use are three: the position matrix 0, TEV colour register 0 and the material colour 0
 *     (GXM_* bits of the pass);
 *   - the draws of the passes are the events the game side wrote the first time in a loop of uses (recorded as they
 *     were written, state events left out; gx_macro_rec_*), and gxback replays them.
 * One use writes one call event with the inputs (gx_macro_play); gxback applies each pass's state to its copy of the GX
 * state and runs the recorded draw events between them. The game side applies the same three states to `gx` (no state
 * event, no dirty marks: the words side did it).
 *
 * Game-agnostic: the game names the passes (state functions) and the inputs; nothing here knows what is drawn. Game
 * thread only. Needs gxsplit and nmap (the bake). Off (gx_macro_play returns 0): the caller draws as before. */
#ifndef PORT3DS_GX_MACRO_H
#define PORT3DS_GX_MACRO_H

#include <stdint.h>

#include "port3ds/gx_ret.h"

#define GXM_PASSES 3
enum {
    GXM_POSMTX0 = 1u, /* GXLoadPosMtxImm(in->mtx, GX_PNMTX0) */
    GXM_TEVREG0 = 2u, /* GXSetTevColor(GX_TEVREG0, in->tev) */
    GXM_MATCOL0 = 4u  /* GXSetChanMatColor(GX_COLOR0A0, in->mat) */
};

typedef void (*GxMacroFn)(void* arg);
typedef struct {
    GxMacroFn state; /* the pass's constant GX state calls (no draws, no inputs); NULL: none */
    uint32_t vars;   /* GXM_*: the inputs this pass writes */
} GxMacroPass;

typedef struct GxMacro {
    GxMacroPass pass[GXM_PASSES];
    void* arg; /* passed to the state functions */
    /* private, zero at start */
    GxRetState* bk[GXM_PASSES];
    uint32_t baked;     /* 0 not yet, 1 baked, 2 refused */
    uint32_t* tmpl;     /* the recorded draws (template pool) */
    uint32_t loop;      /* the loop id the template was recorded in (0: none) */
    uint32_t rej;       /* the loop id a recording was refused in */
    uint32_t registered;
} GxMacro;

typedef struct {
    const float* mtx; /* 3x4 */
    uint8_t tev[4];   /* r, g, b, a */
    uint8_t mat[4];
} GxMacroIn;

/* 1 when macros are on (switch gxmacro=1 with gxsplit and nmap): decided once. */
int gx_macro_enabled(void);
/* A new loop of uses: the draws recorded before are not replayed in it (the game's cache entries and batches may have
 * changed in between). Call it where the uses start. */
void gx_macro_loop(void);
/* One use as one event: 1 when it was drawn (the game side's `gx` holds the state the passes leave); 0: the caller
 * draws the old way (and, if gx_macro_rec_begin says so, records it). */
int gx_macro_play(GxMacro* m, const GxMacroIn* in);
/* Before the old way: 1 when this use is recorded. Then call gx_macro_pass(m, p) before the first GX call of pass p and
 * gx_macro_rec_end(m) after the last. */
int gx_macro_rec_begin(GxMacro* m);
void gx_macro_pass(GxMacro* m, int p);
void gx_macro_rec_end(GxMacro* m);

/* S12 (switch gxmtxev, TEMPORARY): position matrix 0 = view x model and normal matrix 0 = its inverse transpose, as one
 * call event (the two inputs); gxback computes both. 1 when sent (the caller skips MTXConcat, MTXInvXpose and the two
 * loads); 0: the caller does them. The game side's copy of the two matrices is not valid after a 1 (a later load of
 * either is always sent). Game thread only. */
int gx_macro_mtxcat(const float view[3][4], const float model[3][4]);

#endif
