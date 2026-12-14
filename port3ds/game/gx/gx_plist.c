/* Retained draw items as one ring event (switch plmap; port3ds/plist.h, docs/archive/PORT_3DS_PICA_RENDER_DESIGN.md stage 3).
 *
 * What the event replaces. The GX path of a retained item (nmap) runs five steps on core 0: the item's delta applied
 * to `gx` with a mark for every changed word, the class records put in force, the batch's open (its checks of the
 * vertex state and the open event), its close event, the after step. Each step writes into the ring. Here the game
 * side makes one state event: the words the item's own setters marked, the item pointer, the batch token. The words
 * side (gx_split.c, dec_pl) makes the steps in the same order from its own copy of the state. Core 0 applies the delta
 * to `gx` once, with no marks (gx_ret_apply_q), so that the two sides hold the same words after the event and the
 * versions agree; gxsplit=3 checks that at every item.
 *
 * Game thread only (the words side's part is gx_split.c's dec_pl and gx_dlcache.c's gx_dlcache_pl_w). */
#include <string.h>

#include "gx_internal.h"
#include "plat/gpu.h"
#include "plat/plat.h"
#include "port3ds/plist.h"

int pl_mode = -1;

static struct {
    u32 native, why[PL_R_N];
    u32 vchecks;
} s_pl;

int pl_init(void) {
    int m = plat_switch_int("plmap", 0);
    if (m < 0 || m > 2) {
        m = 0;
    }
    if (m != 0) {
        const char* why = NULL;
        if (gx_ret_on() != 1) {
            why = "needs nmap=1";
        } else if (gx_split_mode == 0) {
            why = "needs gxsplit";
        } else if (plat_gpu_chunk_active() == 0) {
            why = "needs gxchunk";
        }
        if (why != NULL) {
            PLOG_W("plmap=%d: off (%s)", m, why);
            m = 0;
        } else {
            PLOG_I("plmap=%d: retained items as one ring event%s", m, m == 2 ? " (verify; use gxchunk=2 for the register compare)" : "");
            if (m == 2 && plat_gpu_chunk_active() != 2) {
                PLOG_W("plmap=2 without gxchunk=2: the chunk words are not compared");
            }
        }
    }
    pl_mode = m;
    return m;
}

int pl_draw(PlItem* it) {
    GxRetMesh* m = it->mesh;
    u32 tg;
    if (pl_mode <= 0 || gx_split_mode == 0) {
        return 0;
    }
    if (m->tok == 0) {
        s_pl.why[PL_R_TOK]++; /* the batch is not learned yet: this draw is the GX path's, which learns it */
        return 0;
    }
    gx_pipe_reset(); /* GXCallDisplayList's raw-command flush */
    if (gx_prim_is_open()) {
        gx_end_open_primitive(__builtin_return_address(0));
    }
    gx_batch_close_open(); /* as the class step of the GX path closes it: a batch open before this item ends first */
    if (!gx_dlcache_pl_begin(m->tok, (const void* const*)m->lists, m->sizes, m->n, &tg)) {
        s_pl.why[PL_R_BATCH]++;
        return 0;
    }
    gx_split_pl(it, it->st, m->tok, tg);
    gx_dlcache_pl_done(m->tok);
    s_pl.native++;
    return 1;
}

void pl_log(u32 frames) {
    if (pl_mode <= 0) {
        return;
    }
    u32 items, vsbad;
    gx_split_pl_stats(&items, &vsbad);
    PLOG_I("plmap %lu frames: items %lu (words side %lu) | gx path: batch not learned %lu, batch refused %lu | batch "
           "vertex state refused on the words side %lu",
           (unsigned long)frames, (unsigned long)s_pl.native, (unsigned long)items, (unsigned long)s_pl.why[PL_R_TOK],
           (unsigned long)s_pl.why[PL_R_BATCH], (unsigned long)vsbad);
    if (pl_mode == 2) {
        u32 c, d;
        gx_ret_vstats(&c, &d);
        PLOG_I("plmap verify: GX state checks %lu differ %lu", (unsigned long)c, (unsigned long)d);
    }
    memset(&s_pl, 0, sizeof(s_pl));
}
