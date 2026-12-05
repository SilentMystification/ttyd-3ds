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
int port_gt_cur = GT2_NONE;
int port_gt_top = GT2_NONE;
PortGtHv port_gt_acc;
static u64 s_sum2[GT2_NSLOT];
static u32 s_cnt2[GT2_NSLOT];
static u64 s_busy;
/* dispDraw callbacks by address (S7): ticks and calls since the last line */
#define CBN 48
static struct { u32 addr, calls; u64 ticks; } s_cb[CBN];
static u32 s_ncb;

const char* const port_gt_name[GT_NSLOT] = {
    "pre", "seq", "card", "bg", "shadow", "anim", "battle", "cam", "window", "map", "hit", "evtmgr", "mapDisp",
    "mario", "mobj", "npc", "fade", "img", "light", "offscreen", "item", "case", "icon", "ext", "psnd",
    "win", "statusWin", "env", "countDown", "nameEnt", "winMgr", "eff", "tail", "camDraw"};
const char* const port_gt_name2[GT2_NSLOT] = {"evtmgrCmd", "camLetterBox", "dispSort", "dispDraw", "sysDummyDraw", "portAnimPreEnd", "dispReInit", "marioUseParty", "marioMotion", "marioMove", "marioChkOverhead", "marioChkGnd", "marioChkGnd2", "marioChkToge", "marioPreDisp", "marioBalloonMain", "marioBottomless", "marioForceMoveMain", "partyMain", "marioCamMain", "marioMainEnd",
    "marioMoveMain", "marioMove_screenPos", "marioCheckWall", "searchFrontWall", "marioChkWallAround", "dou10_yoko_yari", "marioSearchFrontWall_staying", "marioSearchUnder", "marioSearchGround", "marioChkFrontStep", "marioChkRub",
    "p.marioUsePartyMain", "p.driveParty", "p.moveFunc", "p.moveModeWait", "p.party_kemuri", "p.screenPos", "p.partyPreDisp", "p.partyChkWall", "p.partyChkGnd", "p.partySearchGround", "p.partyChkFrontStep", "p.partySearchWallFront", "p.partySearchFrontWall", "p.partySearchHead", "p.partyChkWallAround", "p.partyChkBetweenWalls", "mobjPose", "mobjFunc", "animAdv", "animOut", "evtPri", "(outside)"};

/* collision census, per slot (the innermost running slot, port_gt_cur) */
typedef struct HvSlot { u32 calls, hits, dupFrame, dupPrev; u64 ticks; PortGtHv n; u32 cls[4]; u32 sphCalls, sphVis, sphTri, sphTicks, objxz, objxzTri; } HvSlot;
static HvSlot s_hv[GT2_NSLOT];
static HvSlot s_hvt[GT2_NSLOT]; /* by the outermost GT2 slot */
#define QN 256
static u64 s_qcur[QN], s_qprev[QN];
static u32 s_qcn, s_qpn;

PortGtScope port_gt_scope_begin(int id) {
    PortGtScope s;
    s.gp = port_gp_on > 0 ? port_gp_begin(GP_L2 + id, 3) : 0; /* switch gameprof */
    if (port_gt_on > 0) {
        s.t0 = plat_ticks();
        s.id = id;
        s.prev = port_gt_cur;
        port_gt_cur = id;
    } else {
        s.t0 = 0;
        s.id = -1;
        s.prev = GT2_NONE;
    }
    return s;
}

void port_gt_scope_end(PortGtScope* s) {
    if (s->id >= 0) {
        port_gt_add2(s->id, s->t0);
        port_gt_cur = s->prev;
    }
    if (s->gp) {
        port_gp_end();
    }
}

/* by caller: the return address of the collision call (resolved against the ELF symbols offline) */
typedef struct HvCaller { void* addr; HvSlot h; } HvCaller;
#define NCALLER 96
static HvCaller s_hc[NCALLER];
static u32 s_hcn;

static HvSlot* hv_caller(void* addr) {
    for (u32 i = 0; i < s_hcn; i++) {
        if (s_hc[i].addr == addr) {
            return &s_hc[i].h;
        }
    }
    if (s_hcn < NCALLER) {
        s_hc[s_hcn].addr = addr;
        return &s_hc[s_hcn++].h;
    }
    return &s_hc[NCALLER - 1].h;
}

static void hv_add(HvSlot* h, int cls, u64 ticks, u64 qhash, int hit, u32 dupF, u32 dupP) {
    h->ticks += ticks;
    h->calls++;
    h->hits += hit ? 1 : 0;
    h->cls[cls]++;
    h->n.vis += port_gt_acc.vis;
    h->n.fil += port_gt_acc.fil;
    h->n.sph += port_gt_acc.sph;
    h->n.tri += port_gt_acc.tri;
    h->n.tested += port_gt_acc.tested;
    h->dupFrame += dupF;
    h->dupPrev += dupP;
    (void)qhash;
}

void port_gt_hv_end(int cls, u64 t0, u64 qhash, int hit, void* caller) {
    u64 ticks = plat_ticks() - t0;
    u32 dupF = 0, dupP = 0;
    for (u32 i = 0; i < s_qcn; i++) {
        if (s_qcur[i] == qhash) {
            dupF = 1;
            break;
        }
    }
    for (u32 i = 0; i < s_qpn; i++) {
        if (s_qprev[i] == qhash) {
            dupP = 1;
            break;
        }
    }
    if (s_qcn < QN) {
        s_qcur[s_qcn++] = qhash;
    }
    hv_add(&s_hv[port_gt_cur], cls, ticks, qhash, hit, dupF, dupP);
    hv_add(&s_hvt[port_gt_top], cls, ticks, qhash, hit, dupF, dupP);
    hv_add(hv_caller(caller), cls, ticks, qhash, hit, dupF, dupP);
}

void port_gt_sphere(u32 vis, u32 tri, u64 t0, void* caller) {
    u32 t = (u32)(plat_ticks() - t0);
    HvSlot* h[2] = {&s_hv[port_gt_cur], hv_caller(caller)};
    for (int i = 0; i < 2; i++) {
        h[i]->sphCalls++;
        h[i]->sphVis += vis;
        h[i]->sphTri += tri;
        h[i]->sphTicks += t;
    }
}

void port_gt_objxz(u32 tri, void* caller) {
    HvSlot* h[2] = {&s_hv[port_gt_cur], hv_caller(caller)};
    for (int i = 0; i < 2; i++) {
        h[i]->objxz++;
        h[i]->objxzTri += tri;
    }
}

int port_gt_probe(void) {
    s_every = (u32)plat_switch_int("gxthreadstats", plat_switch_int("gxstats", 0));
    port_gt_on = (plat_switch_int("gametime", 0) > 0 && plat_debug()) ? 1 : 0;
    if (s_every == 0) {
        s_every = 60;
    }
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

void port_gt_cb(const void* callback, u64 t0, u32 cam, u32 mode) {
    u64 d = plat_ticks() - t0;
    u32 a = ((u32)(uintptr_t)callback & 0xFFFFFEu) | ((cam & 15u) << 24) | ((mode & 15u) << 28);
    for (u32 i = 0; i < s_ncb; i++) {
        if (s_cb[i].addr == a) {
            s_cb[i].ticks += d;
            s_cb[i].calls++;
            return;
        }
    }
    if (s_ncb < CBN) {
        s_cb[s_ncb].addr = a;
        s_cb[s_ncb].ticks = d;
        s_cb[s_ncb].calls = 1;
        s_ncb++;
    }
}

static u32 us_of(u64 ticks) {
    return (u32)(ticks / (PLAT_TICKS_PER_SEC / 1000000u) / (s_frames ? s_frames : 1));
}

static void hv_print(const char* name, const HvSlot* h, u32 fr) {
    if (h->calls == 0 && h->sphCalls == 0 && h->objxz == 0) {
        return;
    }
    if (h->calls) {
        PLOG_I("[GAMETIME] hv %s: c %lu us %lu cls %lu/%lu/%lu/%lu ent %lu fil %lu sph %lu tri %lu tst %lu hit %lu dF %lu dP %lu (per frame; c, cls x100; xz/dn/up/any; hit,dF,dP %%)", name,
               (unsigned long)(h->calls * 100 / fr), (unsigned long)us_of(h->ticks), (unsigned long)(h->cls[0] * 100 / fr), (unsigned long)(h->cls[1] * 100 / fr),
               (unsigned long)(h->cls[2] * 100 / fr), (unsigned long)(h->cls[3] * 100 / fr), (unsigned long)(h->n.vis / fr), (unsigned long)(h->n.fil / fr),
               (unsigned long)(h->n.sph / fr), (unsigned long)(h->n.tri / fr), (unsigned long)(h->n.tested / fr), (unsigned long)(h->hits * 100 / h->calls),
               (unsigned long)(h->dupFrame * 100 / h->calls), (unsigned long)(h->dupPrev * 100 / h->calls));
    }
    if (h->sphCalls || h->objxz) {
        PLOG_I("[GAMETIME] hs %s: sphere c %lu vis %lu tri %lu us %lu objxz c %lu tri %lu (per frame, c x100)", name, (unsigned long)(h->sphCalls * 100 / fr),
               (unsigned long)(h->sphVis / fr), (unsigned long)(h->sphTri / fr), (unsigned long)us_of(h->sphTicks), (unsigned long)(h->objxz * 100 / fr),
               (unsigned long)(h->objxzTri / fr));
    }
}

void port_gt_frame(u64 busy_ticks) {
    if (port_gt_on <= 0) {
        return;
    }
    s_busy += busy_ticks;
    memcpy(s_qprev, s_qcur, s_qcn * sizeof(u64));
    s_qpn = s_qcn;
    s_qcn = 0;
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
    {
        u32 fr = s_frames ? s_frames : 1;
        for (int i = 0; i < GT2_NSLOT; i++) {
            hv_print(port_gt_name2[i], &s_hv[i], fr);
        }
        for (int i = 0; i < GT2_NSLOT; i++) {
            char nm[40];
            snprintf(nm, sizeof(nm), "top:%s", port_gt_name2[i]);
            hv_print(nm, &s_hvt[i], fr);
        }
        memset(s_hvt, 0, sizeof(s_hvt));
        for (u32 i = 0; i < s_hcn; i++) {
            char nm[24];
            snprintf(nm, sizeof(nm), "@%08lx", (unsigned long)(uintptr_t)s_hc[i].addr);
            hv_print(nm, &s_hc[i].h, fr);
        }
        memset(s_hv, 0, sizeof(s_hv));
        memset(s_hc, 0, sizeof(s_hc));
        s_hcn = 0;
    }
    for (u32 i = 0; i < s_ncb; i++) {
        PLOG_I("[GAMETIME] cb %08lx us %lu calls %lu", (unsigned long)s_cb[i].addr, (unsigned long)us_of(s_cb[i].ticks),
               (unsigned long)((s_cb[i].calls + s_frames / 2) / s_frames));
    }
    s_ncb = 0;
    memset(s_sum, 0, sizeof(s_sum));
    memset(s_sum2, 0, sizeof(s_sum2));
    memset(s_cnt2, 0, sizeof(s_cnt2));
    s_busy = 0;
    s_frames = 0;
}
