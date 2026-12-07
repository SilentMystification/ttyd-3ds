/* Retained GX objects: a game-agnostic API for drawing items whose GX state and meshes are baked once
 * (docs/PORT_3DS_NATIVE_RENDER.md; the map renderer `nmap` is its first user, src/driver/mapdrv.c).
 *
 *   bake_state: runs a function of GX calls (a material display list, a vertex description, a game material
 *     function) on two scratch GX states and keeps the bytes it writes (port3ds/game/gx/gx_ret_delta.h). Refused
 *     when what it writes depends on state it does not write, or when it draws.
 *   apply: writes those bytes into the GX state (word compare + store) with the dirty bits and version bumps the
 *     setters would make, so later GX draws and GXGet* see the state the calls would have left.
 *   bake_mesh / draw_mesh: a list of packed vertex display lists drawn through the batch (and its gxchunk chunk)
 *     the display-list cache built for them, without walking the list calls; learned from one GX-path draw.
 *
 * Switch nmap (default 0; 2 verify). Needs gxone=1 and gxchunk (and gxbatch, gxthread=0, no gxstatededup); off
 * otherwise (logged once). Only the game thread calls these. */
#ifndef PORT3DS_GX_RET_H
#define PORT3DS_GX_RET_H

#include <stdint.h>

typedef struct GxRetArena GxRetArena;
typedef struct GxRetState GxRetState;
typedef struct {
    const void** lists;
    uint32_t* sizes;
    uint32_t n;
    uint32_t tok; /* the batch that drew these lists last (display-list cache index + 1; 0: not known) */
} GxRetMesh;

/* why an item went to the GX path (counted; gx_ret_log prints them) */
enum {
    GX_RET_R_NONE,
    GX_RET_R_DLREC,   /* a display list is being recorded */
    GX_RET_R_BBOX,    /* the bounding box is armed */
    GX_RET_R_BAKE,    /* the bake was refused (dependent state, arena full, ...) */
    GX_RET_R_KIND,    /* the item is of a kind the renderer leaves to GX (game glue's choice) */
    GX_RET_R_DYN,     /* its state reads inputs that change per frame (game glue's choice) */
    GX_RET_R_KEY,     /* its key changed: drawn by GX and baked again */
    GX_RET_R_CHURN,   /* its key changed too often: GX for good */
    GX_RET_R_FORMAT,  /* its mesh is not packed display lists */
    GX_RET_R_VERIFY,  /* nmap=2: GX path for the reference */
    GX_RET_R_N
};

enum { GX_RET_EX_LIGHTS = 1u << 0 }; /* bake_state: leave the light objects out of the delta */
/* the version counters a delta's calls bump (gx_ret_state_delta's fx) */
enum { GX_RET_FX_VTX = 1, GX_RET_FX_XF = 2, GX_RET_FX_VDESC = 4 };

/* Class records per item (stage 1b): a few (context, konst colour 0) -> record entries; zeroed storage is empty. */
typedef struct {
    uint32_t w[17];
} GxRetCls;

extern int gx_ret_cov; /* nmapcov=1 (long meshes), 2 (and TEV-callback parts) */
int gx_ret_live_nmapfast(int v); /* the live change of nmapfast (0 or 1); 0 if nmap=1 is not running */
extern int gx_ret_mode; /* -1 until the first gx_ret_on, then the switch's value in force */
int gx_ret_init(void);
static inline int gx_ret_on(void) { return gx_ret_mode >= 0 ? gx_ret_mode : gx_ret_init(); }

GxRetArena* gx_ret_arena_new(void);
void gx_ret_arena_free(GxRetArena* a);
void* gx_ret_alloc(GxRetArena* a, uint32_t bytes); /* zeroed, 4-byte aligned; NULL past the nmapkb budget */

GxRetState* gx_ret_bake_state(GxRetArena* a, void (*fn)(void*), void* arg, uint32_t exclude);
/* Inside a bake_state function: the state calls of display list `list`, replayed as GXCallDisplayList replays them
 * (without the display-list cache). A primitive or an unknown command in it refuses the bake. */
void gx_ret_state_list(const void* list, uint32_t nbytes);
int gx_ret_bake_mesh(GxRetArena* a, GxRetMesh* m, const void* const* lists, const uint32_t* sizes, uint32_t n);

/* Per item: GX_RET_R_NONE when the native path may run now, else the reason (count it with gx_ret_count). */
int gx_ret_why_not(void);
void gx_ret_apply(const GxRetState* s);
extern int gx_mapapply;
void gx_ret_prefetch(const void* part2, const GxRetState* s, const GxRetMesh* mn, const GxRetMesh* mc); /* switch mapapply: PLD */
void gx_ret_mapapply_log(void);
/* The delta's words (gx_ret_delta.h layout: nw words), the dirty classes and GX_RET_FX_* bumps it makes when it changes a word
 * (gxsplit's gx macro applies it to both sides' state itself). */
const uint32_t* gx_ret_state_delta(const GxRetState* s, uint32_t* nw, uint32_t* dirty, uint32_t* fx);
void gx_ret_draw_mesh(GxRetMesh* m);
/* plmap (port3ds/plist.h): the delta applied to `gx` with no marks and no dirty bits (the words side applies the same
 * delta itself from the item's event; the version counters go up as gx_ret_apply's do), and whether it writes a word
 * of the class context. */
void gx_ret_apply_q(const GxRetState* s);
int gx_ret_state_ctx(const GxRetState* s);
void gx_ret_vstats(uint32_t* checks, uint32_t* diff); /* the state compare's totals of the window (nmap=2, plmap=2) */
void gx_ret_count(int reason); /* GX_RET_R_NONE: drawn native */

/* Class ids without looking at the GX state (stage 1b). Per native item:
 *   ctx = gx_ret_ctx() at its start, before any GX call of its own: the id of the GX state around it (pixel engine,
 *     fog, scissor, viewport, TEV registers, konst colours 1-3, swap tables, second colour channel). Looked up again
 *     only when that state may have changed (a class marked dirty, another draw built the state, the last item's
 *     deltas wrote such a word); else the id in force, with no look at the state.
 *   its own GX calls (konst colour 0, texture coordinates), its deltas (gx_ret_apply), then
 *   gx_ret_classes(cls, ctx): the record kept for (ctx, konst colour 0) goes in force (the ids to the back end, which
 *     compares only them); without one, the state is built from the GX state and its record kept;
 *   the mesh (gx_ret_draw_mesh); then gx_ret_ctx_after(the item's deltas). */
uint32_t gx_ret_ctx(void);
void gx_ret_classes(GxRetCls* cls, uint32_t ctx);
void gx_ret_ctx_after(const GxRetState* a, const GxRetState* b);

/* nmap=2, around one item: begin (before its state), mid (after the native apply: keeps its result and puts the
 * state back), end (after the GX path's state calls: compares the two). */
void gx_ret_vbegin(void);
void gx_ret_vmid(void);
void gx_ret_vend(uint32_t tag);
void gx_ret_vmesh(GxRetMesh* m); /* draws the mesh by the GX path; the batch it used against the learned one */
/* after gx_ret_classes: the state it put in force against a full build from the GX state (blocks, kept state, units) */
void gx_ret_vclasses(uint32_t tag);

void gx_ret_log(uint32_t frames);

/* Slots (switch nanimmat, Debug mode, TEMPORARY; docs/PORT_3DS_ICACHE_CORE0.md "nanimmat"): one stored state delta per
 * item for a run of setters whose result is a pure function of a caller-made key. The caller keeps one GxRetSlot per item
 * (zeroed storage is empty) and builds the key from every input the setters read; a run it cannot key it does not give
 * here (its own fallback, counted with gx_ret_slot_note).
 *   gx_ret_slot_run: key equal to the slot's stored key: the stored delta is applied (gx_ret_apply). Else fn(arg) is baked
 *     (the two scratch runs of gx_ret_bake_state, npcmemo held off), the delta stored with the key in a fixed pool (full:
 *     the pool is emptied, every slot made empty by an epoch) and applied. verify != 0: the delta is applied, the state
 *     put back, fn(arg) runs on the real state (its result stays) and the two results are compared: the state bytes but
 *     the version, the dirty bits fn set, the version bumps fn made, the marks of the changed words; a difference is
 *     logged "<name> verify: mismatch ..." (16 at most) and counted. Returns 0 when nothing ran (the caller makes its own
 *     calls): a display list records, the item's own key words (those not in `soft`, bit i: word i) changed
 *     GX_RET_SLOT_CHURN times in a row (then GX_RET_SLOT_BACKOFF runs on the caller's path, then tried again), or its
 *     bake was refused twice (the caller's path until the slot is zeroed). Words in `soft` (shared inputs such as an
 *     environment id: a fade changes every item's key for a while) miss and bake but do not count toward the churn.
 * Needs nmap (the bake's buffers); gx_ret_slot_init returns 0 without it. Game thread only. */
typedef struct {
    uint32_t epoch;
    void* ent;
    uint8_t miss, fail, off, pad; /* off 1: churn (pad: runs left), 2: refused */
} GxRetSlot;
#define GX_RET_SLOT_CHURN 4
#define GX_RET_SLOT_BACKOFF 240
#define GX_RET_SLOT_KEYW 32
int gx_ret_slot_init(const char* name, const char* const* reasons, uint32_t nreasons, uint32_t pool_kb);
int gx_ret_slot_run(GxRetSlot* s, const uint32_t* key, uint32_t nk, uint32_t soft, void (*fn)(void*), void* arg, int verify,
                    uint32_t tag);
void gx_ret_slot_note(uint32_t reason); /* the caller's fallback reason (< 8), counted for the window's line */

#endif
