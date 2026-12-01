/* Live switch changes (tests; docs/PORT_3DS_TESTING.md, "Live changes"): the game's allow-list for the PC tool's
 * `devupdate.py set key=value` (plat/devupdate.c queues the change, plat_live_poll applies it at a frame boundary).
 *
 * A switch is on the list only when its read site was checked: its value is tested per call or per draw (the "Hot" column of
 * docs/PORT_3DS_SWITCHES.md), a change between two frames leaves no state behind that needs a rebuild, and it needs no memory
 * set up at boot. Init-time switches (gxsplit, resmode, efbpack, vramtable, nmap, gxone, gxchunk, ...) are refused: the
 * value picks memory, threads or a code path once. To add a switch: write its setter beside its cached value (game thread,
 * frame boundary), add one row here, and document it in the ledger and in PORT_3DS_TESTING.md.
 *
 * Accepted: logs "live: <key>=<value> at game frame F". Refused: "live: <key> not live-safe" (plat/devupdate.c).
 * Cost when unused: plat_live_poll is one load per frame; the whole file does nothing in Debug mode off (no update server). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dolphin/types.h"
#include "plat/plat.h"
#include "port3ds/gx_ret.h"
#include "port3ds/gxmemo.h"
#include "test_mode.h"

void hitfastSetLive(s32 m);                  /* src/driver/hitdrv.c */
int gx_split_live_pub(int pb);               /* gx/gx_split.c */
extern int gx_split_thr;

typedef struct {
    const char* key;
    int lo, hi;   /* the values accepted */
    const char* needs; /* "": nothing; else a precondition checked by ok() */
    int (*ok)(void);     /* NULL, or 0 = not possible now (the reason is `needs`) */
    int (*apply)(int v); /* game thread; returns 0 if it could not apply */
} LiveSwitch;

static int split_thread_up(void) { return gx_split_thr != 0; }
static int nmap_running(void) { return gx_ret_mode == 1 && !gx_split_thr; }

void port_vi_set_vsync0(int on); /* game/vi.c */
static int ap_vsync(int v) { port_vi_set_vsync0(v == 0); return 1; }
static int ap_hitfast(int v) { hitfastSetLive(v); return 1; }
static int ap_npcmemo(int v) { gx_memo_live_set(v); return 1; }
static int ap_nmapfast(int v) { return gx_ret_live_nmapfast(v); }
static int ap_gxsplitpub(int v) { return gx_split_live_pub(v); }

static const LiveSwitch k_live[] = {
    /* collision rays: the entry walk tests the box pointer per entry, boxes of the loaded map stay as they are */
    /* measurement: 0 = no retrace wait, one virtual retrace per game frame (Debug mode only) */
    {"vsync", 0, 1, "", NULL, ap_vsync},
    {"hitfast", 0, 1, "", NULL, ap_hitfast},
    /* GX setter memo: entries are emptied at the change; =2 (verify) keeps per-call snapshots, not live */
    {"npcmemo", 0, 1, "", NULL, ap_npcmemo},
    /* native map parts' uniform shortcuts: a full copy is kept in both modes; the words side must be on the game thread */
    {"nmapfast", 0, 1, "needs nmap=1 and no gxsplit=1", nmap_running, ap_nmapfast},
    /* decode thread's read-index store interval: one 32-bit word */
    {"gxsplitpub", 0, 4096, "needs gxsplit=1", split_thread_up, ap_gxsplitpub},
};

static const LiveSwitch* find(const char* key) {
    size_t i;
    for (i = 0; i < sizeof(k_live) / sizeof(k_live[0]); i++) {
        if (strcmp(k_live[i].key, key) == 0) {
            return &k_live[i];
        }
    }
    return NULL;
}

/* Any thread (the update server's): a pure lookup. */
static int live_allow(const char* key, const char* value, char* why, size_t why_n) {
    const LiveSwitch* s = find(key);
    char* end;
    long v;
    if (s == NULL) {
        snprintf(why, why_n, "init-time or not checked");
        return 0;
    }
    v = strtol(value, &end, 10);
    if (end == value || *end != '\0' || v < s->lo || v > s->hi) {
        snprintf(why, why_n, "value must be %d..%d", s->lo, s->hi);
        return 0;
    }
    if (s->ok != NULL && !s->ok()) {
        snprintf(why, why_n, "%s", s->needs);
        return 0;
    }
    return 1;
}

/* The game thread, at the frame boundary. */
static void live_apply(const char* key, const char* value) {
    const LiveSwitch* s = find(key);
    if (s == NULL) {
        return;
    }
    if (s->ok != NULL && !s->ok()) {
        PLOG_W("live: %s not live-safe: %s", key, s->needs);
        return;
    }
    if (!s->apply((int)strtol(value, NULL, 10))) {
        PLOG_W("live: %s not live-safe: %s", key, s->needs[0] != '\0' ? s->needs : "not applied");
        return;
    }
    plat_switch_override(key, value);
    PLOG_I("live: %s=%s at game frame %lu", key, value, (unsigned long)tst_cur_frame());
}

/* Once per game frame (vi.c frame_hooks): registers the list at the first call, then takes the queued changes. */
void tst_live_frame(void) {
    static int s_registered;
    if (__builtin_expect(!s_registered, 0)) {
        s_registered = 1;
        plat_live_register(live_allow, live_apply);
    }
    plat_live_poll();
}
