/* Retained draw items as one ring event (stage 3 of docs/archive/PORT_3DS_PICA_RENDER_DESIGN.md; switch plmap).
 *
 * An item is a game object's retained record: the GX state delta its calls leave (gx_ret.h bake), its mesh (the
 * packed lists' batch) and its class records. The game drives it with `pl_draw`: one ring event ("EV_PL") that carries
 * the item pointer and the words the game's own per-frame setters wrote, in place of the five steps of the GX path
 * (delta apply with marks, context, classes, batch open, batch close, after step). The core 2 side (gx_split.c)
 * applies the item's delta to its own copy of the GX state, puts the item's classes in force and draws the batch.
 * The GX state on core 0 (`gx`) is brought up to date at once by the same delta, without marks and without an event
 * of its own: both sides hold the same words after the event (gxsplit=3 checks it), so no `pl_sync` is needed yet.
 *
 * Switch plmap (default 0; 1 on; 2 verify): needs nmap, gxsplit and gxchunk (off otherwise, logged once).
 * plmap=2 runs the GX path of every item beside the event (the state compare of nmap=2) and turns on gxchunk=2's
 * register-file compare through pica_model. Only the game thread calls these. */
#ifndef PORT3DS_PLIST_H
#define PORT3DS_PLIST_H

#include <stdint.h>

#include "port3ds/gx_ret.h"

typedef struct PlItem {
    const GxRetState* st; /* the state the item's GX calls leave (a delta, gx_ret_bake_state) */
    GxRetMesh* mesh;      /* its packed lists (the batch token is learned by a GX-path draw) */
    GxRetCls* cls;        /* class records by (context, konst colour 0) */
} PlItem;

extern int pl_mode; /* -1 until the first pl_on, then the switch's value in force */
int pl_init(void);
static inline int pl_on(void) { return pl_mode >= 0 ? pl_mode : pl_init(); }

/* Why an item went the GX way (counted; pl_log prints them). */
enum { PL_R_NONE, PL_R_NOTOK, PL_R_TOK, PL_R_BATCH, PL_R_N };

static inline void pl_item_set(PlItem* it, const GxRetState* st, GxRetMesh* mesh, GxRetCls* cls) {
    it->st = st;
    it->mesh = mesh;
    it->cls = cls;
}

/* The item is drawn as one event, after the context step (gx_ret_ctx) and the game's per-frame setters of the item
 * (they wrote their words into `gx` with marks). 1: drawn, and `gx` holds the item's state; 0: nothing was done, the
 * caller goes on with gx_ret_apply, gx_ret_classes and gx_ret_draw_mesh. */
int pl_draw(PlItem* it);

/* plmap=2 (verify) totals of the window, and the line of the gxthreadstats output. */
void pl_log(uint32_t frames);

#endif
