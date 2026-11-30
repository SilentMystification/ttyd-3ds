/* Game-time census (Debug mode only, gxthreadstats=N; port3ds/include/port3ds/gamepar.h): per-subsystem ticks on the
 * game thread. One tick read per mark, no locks, no allocation; with the census off a mark is one load and a
 * branch. The census reads the clock and writes its own counters only: no game state changes. */
#include <stdio.h>
#include <string.h>

#include "plat/plat.h"
#include "port3ds/gamepar.h"

int port_gt_on = -1;
int port_gt_sub;
static u32 s_every, s_frames;
static u64 s_t;             /* the clock of the last mark */
static u64 s_sum[GT_NSLOT]; /* ticks per slot since the last line */
static u64 s_sum2[GT2_NSLOT];
static u32 s_cnt2[GT2_NSLOT];
static u64 s_busy;

const char* const port_gt_name[GT_NSLOT] = {
    "pre", "seq", "card", "bg", "shadow", "anim", "battle", "cam", "window", "map", "hit", "evtmgr", "mapDisp",
    "mario", "mobj", "npc", "fade", "img", "light", "offscreen", "item", "case", "icon", "ext", "psnd",
    "win", "statusWin", "env", "countDown", "nameEnt", "winMgr", "eff", "tail", "camDraw"};
const char* const port_gt_name2[GT2_NSLOT] = {"evtmgrCmd", "camLetterBox", "dispSort", "dispDraw", "sysDummyDraw", "portAnimPreEnd", "dispReInit", "marioUseParty", "marioMotion", "marioMove", "marioChkOverhead", "marioChkGnd", "marioChkGnd2", "marioChkToge", "marioPreDisp", "marioBalloonMain", "marioBottomless", "marioForceMoveMain", "partyMain", "marioCamMain", "marioMainEnd"};

int port_gt_probe(void) {
    s_every = (u32)plat_switch_int("gxthreadstats", plat_switch_int("gxstats", 0));
    port_gt_on = (s_every > 0 && plat_debug()) ? 1 : 0;
    port_gt_sub = port_gt_on ? plat_switch_int("gametime2", 0) : 0;
    if (port_gt_on) {
        PLOG_I("gametime: per-subsystem game-thread timers, a line every %lu frames", (unsigned long)s_every);
    }
    return port_gt_on;
}

void port_gt_begin(void) {
    s_t = plat_ticks();
}

void port_gt_mark(int slot) {
    u64 now = plat_ticks();
    s_sum[slot] += now - s_t;
    s_t = now;
}

u64 port_gt_t0(void) {
    return plat_ticks();
}

void port_gt_add2(int id, u64 t0) {
    s_sum2[id] += plat_ticks() - t0;
    s_cnt2[id]++;
}

static u32 us_of(u64 ticks) {
    return (u32)(ticks / (PLAT_TICKS_PER_SEC / 1000000u) / (s_frames ? s_frames : 1));
}

void port_gt_frame(u64 busy_ticks) {
    if (port_gt_on <= 0) {
        return;
    }
    s_busy += busy_ticks;
    if (++s_frames < s_every) {
        return;
    }
    u64 sum = 0;
    for (int i = 0; i < GT_NSLOT; i++) {
        sum += s_sum[i];
    }
    u32 busy = us_of(s_busy), sm = us_of(sum);
    PLOG_I("[GAMETIME] %lu frames: busy %lu us, marked sum %lu us, other %ld us (per frame)", (unsigned long)s_frames,
           (unsigned long)busy, (unsigned long)sm, (long)busy - (long)sm);
    char line[240];
    int n = 0;
    line[0] = '\0';
    for (int i = 0; i < GT_NSLOT; i++) {
        n += snprintf(line + n, sizeof(line) - (size_t)n, " %s=%lu", port_gt_name[i], (unsigned long)us_of(s_sum[i]));
        if (n > 170 || i == GT_NSLOT - 1) {
            PLOG_I("[GAMETIME] us:%s", line);
            n = 0;
            line[0] = '\0';
        }
    }
    n = 0;
    line[0] = '\0';
    for (int i = 0; i < GT2_NSLOT; i++) {
        if (s_cnt2[i] == 0) {
            continue;
        }
        n += snprintf(line + n, sizeof(line) - (size_t)n, " %s=%lu/%lu", port_gt_name2[i], (unsigned long)us_of(s_sum2[i]),
                      (unsigned long)((s_cnt2[i] + s_frames / 2) / s_frames));
        if (n > 170) {
            PLOG_I("[GAMETIME] sub us/calls:%s", line);
            n = 0;
            line[0] = '\0';
        }
    }
    if (n > 0) {
        PLOG_I("[GAMETIME] sub us/calls:%s", line);
    }
    memset(s_sum, 0, sizeof(s_sum));
    memset(s_sum2, 0, sizeof(s_sum2));
    memset(s_cnt2, 0, sizeof(s_cnt2));
    s_busy = 0;
    s_frames = 0;
}
