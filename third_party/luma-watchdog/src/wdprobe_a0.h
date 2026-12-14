/*
*   This file is part of Luma3DS
*   Copyright (C) 2016-2020 Aurora Wright, TuxSH
*
*   This program is free software: you can redistribute it and/or modify
*   it under the terms of the GNU General Public License as published by
*   the Free Software Foundation, either version 3 of the License, or
*   (at your option) any later version.
*
*   This program is distributed in the hope that it will be useful,
*   but WITHOUT ANY WARRANTY; without even the implied warranty of
*   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
*   GNU General Public License for more details.
*
*   You should have received a copy of the GNU General Public License
*   along with this program.  If not, see <http://www.gnu.org/licenses/>.
*
*   Additional Terms 7.b and 7.c of GPLv3 apply to this file:
*       * Requiring preservation of specified reasonable legal notices or
*         author attributions in that material or in the Appropriate Legal
*         Notices displayed by works containing it.
*       * Prohibiting misrepresentation of the origin of that material,
*         or requiring that modified versions of such material be marked in
*         reasonable ways as different from the original version.
*
*   MODIFIED VERSION: this file belongs to the "ctrdk-wd" modification of
*   Luma3DS (ARM9 liveness probe, exception auto-continue). It is NOT the
*   original Luma3DS. Do not report problems with it to the Luma3DS authors.
*/

#pragma once

#include "wdhb.h"       //ctrdk-wd patch 0009: heartbeat reader state machine (WdHb)

/* ctrdk-wd stage A0 (docs/archive/ARM9_COPROCESSOR_DESIGN.md): pure helpers for the read-only dry-run survey. No Luma
   dependency except the types u32 and bool, so the host self-test (third_party/luma-watchdog/selftest) compiles
   this same file. build.sh copies it to arm9/source/ of the Luma checkout. Nothing here writes to its inputs. */

/* ---- CP15 MCR decode ---- */

typedef struct { u32 opc1, crn, rt, opc2, crm; } WdMcr;

/* "mcr p15, opc1, rt, crn, crm, opc2", condition AL. false for every other word. */
static inline bool wdDecodeMcrP15(u32 w, WdMcr *m)
{
    if((w & 0xFF100F10u) != 0xEE000F10u) return false;
    m->opc1 = (w >> 21) & 7;
    m->crn  = (w >> 16) & 15;
    m->rt   = (w >> 12) & 15;
    m->opc2 = (w >> 5) & 7;
    m->crm  = w & 15;
    return true;
}

/* ---- walk back from an MCR to the value in its source register ---- */

static inline u32 wdRotImm(u32 w)
{
    u32 imm = w & 0xFF, rot = ((w >> 8) & 15) * 2;
    return rot == 0 ? imm : (imm >> rot) | (imm << (32 - rot));
}

/* Value held by register 'reg' just before the word at index 'idx' of the image (image address 'base', 'n' words).
   Looks back at most 'back' words and understands: mov/mvn #imm, ldr from a PC literal inside the image, and
   orr/add/sub #imm on a register that is itself resolved. Anything else that writes the register, any branch, or a
   conditional write: unresolved (0). 1 = resolved. Never reads outside the image. */
static inline int wdResolveReg(const u32 *img, u32 base, u32 n, u32 idx, u32 reg, u32 back, u32 *val)
{
    if(reg > 14) return 0;
    for(u32 k = 1; k <= back && k <= idx; k++)
    {
        u32 j = idx - k, w = img[j];
        u32 cls = (w >> 26) & 3;
        bool cond = (w >> 28) != 0xE;

        if(cls == 0)
        {
            u32 op = (w >> 21) & 15, s = (w >> 20) & 1, isImm = (w >> 25) & 1;
            if(!isImm && (w & 0x90) == 0x90)
            {
                //multiply / halfword transfer / swap: Rd is at 15:12 or 19:16, just refuse if it is ours
                if(((w >> 12) & 15) == reg || ((w >> 16) & 15) == reg) return 0;
                continue;
            }
            if(op >= 8 && op <= 11 && s) continue;   //tst teq cmp cmn
            if(((w >> 12) & 15) != reg) continue;
            if(cond || !isImm) return 0;
            u32 imm = wdRotImm(w);
            if(op == 13) { *val = imm; return 1; }
            if(op == 15) { *val = ~imm; return 1; }
            if((op == 12 || op == 4 || op == 2) && ((w >> 16) & 15) == reg)
            {
                u32 prev;
                if(!wdResolveReg(img, base, n, j, reg, back - k, &prev)) return 0;
                *val = op == 12 ? (prev | imm) : op == 4 ? prev + imm : prev - imm;
                return 1;
            }
            return 0;
        }
        else if(cls == 1)
        {
            if(((w >> 20) & 1) == 0 || ((w >> 12) & 15) != reg) continue;   //not a load into reg
            if(cond || (w & 0x0F7F0000u) != 0x051F0000u) return 0;           //ldr rD, [pc, #+-imm] only
            u32 pc = base + 4 * j + 8, off = w & 0xFFF;
            u32 addr = ((w >> 23) & 1) ? pc + off : pc - off;
            if(addr < base || (addr & 3) != 0 || (addr - base) / 4 >= n) return 0;
            *val = img[(addr - base) / 4];
            return 1;
        }
        else if(cls == 2)
        {
            if(((w >> 25) & 7) == 5) return 0;                              //b/bl: earlier words may not be the fall-through
            if(((w >> 20) & 1) && ((w >> reg) & 1)) return 0;               //ldm that loads reg
        }
        else
        {
            if((w & 0x0F100010u) == 0x0E100010u && ((w >> 12) & 15) == reg) return 0;   //mrc into reg
        }
    }
    return 0;
}

/* ---- MPU model (ARM946E-S CP15) ---- */

typedef struct
{
    u32 reg[8];                 //c6 region base/size/enable
    u32 dCache, iCache, dBuf;   //c2 data/instr cacheable bits, c3 data bufferable bits (bit i = region i)
    u32 apD, apI;               //c5 extended access permissions (4 bits per region)
    u32 apDStd, apIStd;         //c5 standard access permissions (2 bits per region)
    u32 ctrl;                   //c1 control
    u32 have;                   //which fields are known, WD_HAVE_*
    u32 writes[8];              //number of c6 writes seen per region
} WdMpu;

#define WD_HAVE_REG(i)  (1u << (i))
#define WD_HAVE_DC      (1u << 8)
#define WD_HAVE_IC      (1u << 9)
#define WD_HAVE_DB      (1u << 10)
#define WD_HAVE_APD     (1u << 11)
#define WD_HAVE_API     (1u << 12)
#define WD_HAVE_APDS    (1u << 13)
#define WD_HAVE_APIS    (1u << 14)
#define WD_HAVE_CTRL    (1u << 15)

/* Records the value written by an MCR into the model (last write wins). Returns true if the MCR is an MPU one. */
static inline bool wdMpuAbsorb(WdMpu *m, const WdMcr *c, u32 v)
{
    if(c->opc1 != 0) return false;
    if(c->crn == 6 && c->opc2 == 0 && c->crm < 8) { m->reg[c->crm] = v; m->have |= WD_HAVE_REG(c->crm); m->writes[c->crm]++; return true; }
    if(c->crm != 0) return false;
    if(c->crn == 2 && c->opc2 == 0) { m->dCache = v; m->have |= WD_HAVE_DC; return true; }
    if(c->crn == 2 && c->opc2 == 1) { m->iCache = v; m->have |= WD_HAVE_IC; return true; }
    if(c->crn == 3 && c->opc2 == 0) { m->dBuf = v; m->have |= WD_HAVE_DB; return true; }
    if(c->crn == 5 && c->opc2 == 0) { m->apDStd = v; m->have |= WD_HAVE_APDS; return true; }
    if(c->crn == 5 && c->opc2 == 1) { m->apIStd = v; m->have |= WD_HAVE_APIS; return true; }
    if(c->crn == 5 && c->opc2 == 2) { m->apD = v; m->have |= WD_HAVE_APD; return true; }
    if(c->crn == 5 && c->opc2 == 3) { m->apI = v; m->have |= WD_HAVE_API; return true; }
    if(c->crn == 1 && c->opc2 == 0) { m->ctrl = v; m->have |= WD_HAVE_CTRL; return true; }
    return false;
}

/* c6 value: base (4 KB aligned), size as a power of two (log2, 12..32), enable bit. */
static inline void wdMpuRegion(u32 v, u32 *base, u32 *log2size, u32 *enabled)
{
    *base = v & 0xFFFFF000u;
    *log2size = ((v >> 1) & 0x1F) + 1;
    *enabled = v & 1;
}

static inline bool wdMpuRegionHas(u32 v, u32 addr)
{
    u32 base, lg, en;
    wdMpuRegion(v, &base, &lg, &en);
    if(!en || lg < 12) return false;
    if(lg >= 32) return true;
    return addr >= base && (addr - base) < (1u << lg);
}

/* Highest-numbered enabled region that contains addr (the ARM946E-S gives it priority), -1 if none. */
static inline int wdMpuLookup(const WdMpu *m, u32 addr)
{
    for(int i = 7; i >= 0; i--)
        if((m->have & WD_HAVE_REG(i)) && wdMpuRegionHas(m->reg[i], addr)) return i;
    return -1;
}

/* Access permission field of the extended AP registers (c5 opc2 2/3), 4 bits. */
static inline const char *wdApName(u32 ap)
{
    switch(ap & 15)
    {
        case 0: return "none";
        case 1: return "priv RW";
        case 2: return "priv RW, user RO";
        case 3: return "RW";
        case 5: return "priv RO";
        case 6: return "RO";
        default: return "reserved";
    }
}

/* ---- pattern scan ---- */

/* Indices of words w with (w & mask) == val, in order. Stores at most 'max' of them in out, returns the total. */
static inline u32 wdFindMasked(const u32 *img, u32 n, u32 mask, u32 val, u32 *out, u32 max)
{
    u32 total = 0;
    for(u32 i = 0; i < n; i++)
        if((img[i] & mask) == val)
        {
            if(total < max) out[total] = i;
            total++;
        }
    return total;
}

/* Is there a B/BL in the words idx .. idx+win-1 that jumps back to a word in idx-win .. idx? Returns the target index + 1, else 0
   (a short loop around the WFI at idx). */
static inline u32 wdLoopAround(const u32 *img, u32 base, u32 n, u32 idx, u32 win)
{
    u32 lo = idx >= win ? idx - win : 0;
    for(u32 j = idx; j < idx + win && j < n; j++)
    {
        u32 t;
        if(((img[j] & 0x0E000000u) != 0x0A000000u)) continue;
        s32 d = ((s32)(img[j] << 8)) >> 6;
        t = base + 4 * j + 8 + (u32)d;
        if(t >= base + 4 * lo && t <= base + 4 * idx) return (t - base) / 4 + 1;
    }
    return 0;
}

/* "wfi; b wfi": the WFI at idx is followed by an unconditional B whose target is the WFI itself or up to 2 words before
   it. That is the shape of a real idle thread. A WFI in a sleep or power path has other code after it. */
static inline bool wdTightIdle(const u32 *img, u32 base, u32 n, u32 idx)
{
    if(idx + 1 >= n) return false;
    u32 w = img[idx + 1];
    if((w >> 24) != 0xEA) return false;
    s32 d = ((s32)(w << 8)) >> 6;
    u32 t = base + 4 * (idx + 1) + 8 + (u32)d;
    u32 lo = idx >= 2 ? idx - 2 : 0;
    return t >= base + 4 * lo && t <= base + 4 * idx;
}

/* ---- ARM9 RAM free ranges ---- */

typedef struct { u32 lo, hi; } WdRange;   /* [lo, hi) */

/* Gaps of [winLo, winHi) not covered by any of the 'nUsed' ranges. Writes at most maxOut, returns the number written.
   No sort, no allocation; at most 2*nUsed+2 rounds. */
static inline u32 wdFreeRanges(const WdRange *used, u32 nUsed, u32 winLo, u32 winHi, WdRange *out, u32 maxOut)
{
    u32 cur = winLo, cnt = 0;
    for(u32 round = 0; cur < winHi && round < 2 * nUsed + 2; round++)
    {
        bool moved = false;
        for(u32 i = 0; i < nUsed; i++)
            if(used[i].lo < used[i].hi && used[i].lo <= cur && cur < used[i].hi) { cur = used[i].hi; moved = true; }
        if(moved) continue;
        u32 next = winHi;
        for(u32 i = 0; i < nUsed; i++)
            if(used[i].lo < used[i].hi && used[i].lo > cur && used[i].lo < next) next = used[i].lo;
        if(cnt < maxOut) { out[cnt].lo = cur; out[cnt].hi = next; cnt++; }
        cur = next;
    }
    return cnt;
}

/* ---- timer arithmetic ---- */

#define WD_TIMER_KHZ 67028u        /* ARM9 timer prescaler F/1: 67.027964 MHz */

/* ARM9 core clock in MHz*100 from 'cycles' executed (<= 640000) in 'ticks' timer ticks. 0 if out of range. */
static inline u32 wdCpuMhzX100(u32 cycles, u32 ticks)
{
    if(ticks == 0 || cycles > 640000u) return 0;
    return (cycles * 6703u + ticks / 2) / ticks;
}

/* Loop iterations per millisecond, iters <= 64000. */
static inline u32 wdLoopsPerMs(u32 iters, u32 ticks)
{
    if(ticks == 0 || iters > 64000u) return 0;
    return (iters * WD_TIMER_KHZ + ticks / 2) / ticks;
}


/* ---- documented Kernel9 MPU regions (3dbrew "Memory layout", ARM9 MPU Regions, NATIVE_FIRM ARM9 kernel) ---- */

/* Regions the NATIVE_FIRM ARM9 kernel crt0 sets, >= 8.0.0-18 (region 2 and 5 are 1 MB / 128 MB before that; 6 is 256 KB before
   3.0.0-5, 7 is 64 KB before 3.0.0-5). log2 of the size. The same table for the Old3DS and the New3DS (3dbrew). */
static const struct { u32 base, lg; } wdDocK9Region[8] __attribute__((unused)) = {
    { 0xFFFF0000u, 15 }, { 0x01FF8000u, 15 }, { 0x08000000u, 21 }, { 0x10000000u, 17 },
    { 0x10100000u, 19 }, { 0x20000000u, 28 }, { 0x08000000u, 17 }, { 0x08020000u, 15 },
};

/* 0 = region not seen in the model, 1 = matches the documented table, 2 = older documented size (region 2: 1 MB, region 5: 128 MB),
   3 = differs. A disabled region counts as 3. */
static inline u32 wdMpuDocMatch(const WdMpu *m, u32 i)
{
    if(i > 7 || !(m->have & WD_HAVE_REG(i))) return 0;
    u32 base, lg, en;
    wdMpuRegion(m->reg[i], &base, &lg, &en);
    if(!en || base != wdDocK9Region[i].base) return 3;
    if(lg == wdDocK9Region[i].lg) return 1;
    if((i == 2 && lg == 20) || (i == 5 && lg == 27)) return 2;
    return 3;
}

/* The single enabled region (highest number wins) that holds both lo and hi-1, -1 when there is none or the range spans two. */
static inline int wdMpuSpanRegion(const WdMpu *m, u32 lo, u32 hi)
{
    if(hi <= lo) return -1;
    int a = wdMpuLookup(m, lo), b = wdMpuLookup(m, hi - 1);
    return a == b ? a : -1;
}

/* Words w of img[0..n) with lo <= w < hi (literal pool entries that point into an address window, e.g. the timer registers). */
static inline u32 wdFindWordRange(const u32 *img, u32 n, u32 lo, u32 hi, u32 *out, u32 max)
{
    u32 total = 0;
    for(u32 i = 0; i < n; i++)
        if(img[i] >= lo && img[i] < hi)
        {
            if(total < max) out[total] = i;
            total++;
        }
    return total;
}

/* 16 bit timer: ticks between two reads of TIMER_VAL when less than one wrap happened. */
static inline u32 wdTicks16(u32 a, u32 b) { return (b - a) & 0xFFFFu; }


/* ---- live Kernel9 snapshot (taken by the IRQ hook the first time it runs inside Kernel9; read-only mrc and ldr) ---- */

#define WD_LIVE_MAGIC   0x4C495645u     /* "LIVE" */
#define WD_LIVE_VERSION 2u              /* 2: the heartbeat watchdog state (WdWd) replaces the reserved words */

/* Heartbeat watchdog state (patch 0009, "arm wd"), kept inside the live snapshot so that a trip record and a surviving ITCM show the same data. */
typedef struct
{
    u32 limit;          /* trip time in timer 2 ticks (F/1024), set at patch time; 0 = watchdog off */
    u32 fail;           /* 0 ok; 1 timer 2 was busy or its IRQ enabled at the start; 2 timer 2 or its IRQ enable changed later */
    u32 now;            /* time: timer 2 ticks since the first hook run */
    u32 lastV;          /* last timer 2 value read */
    u32 started;        /* 1 after timer 2 was started */
    u32 tripTry;        /* number of reboot attempts */
    u32 tripLast;       /* time of the last reboot attempt */
    WdHb hb;            /* reader state (wdhb.h) */
} WdWd;

/* 256 bytes at WD_LIVE_ADDR in ITCM (ctrdk_api.h). Written by wdprobeIrqC, read and cleared by the next payload run (if ITCM
   survived the reboot: UNVERIFIED). Only plain 32 bit fields. */
typedef struct
{
    u32 magic, version;
    u32 ctrl;                               //c1,c0,0
    u32 reg[8];                             //c6,c0..c7,0
    u32 dCache, iCache, dBuf;               //c2,c0,0 / c2,c0,1 / c3,c0,0
    u32 apDStd, apIStd, apD, apI;           //c5,c0,0..3
    u32 dtcm, itcm;                         //c9,c1,0 / c9,c1,1
    u32 timerCnt[4];                        //0x10003002 + 4n at hook time
    u32 extMem;                             //0x10000200 byte (N3DS CFG9_EXTMEMCNT9; not meaningful on O3DS)
    u32 pxiSync0, pxiCnt0;                  //0x10008000 / 0x10008004 at the first hook run
    u32 pxiSync1;                           //0x10008000 at the PXI_SAMPLE_TICK-th timer tick
    u32 pxiLast, pxiChanges, ticks;         //last value seen on a timer tick, number of changes, timer ticks counted
    WdWd wd;                                //heartbeat watchdog state
} WdLive;

/* ---- trip record (patch 0009): written by the ARM9 hook before the MCU reboot, read and cleared by the next payload boot ---- */

/* FCRAM address of the trip record. Reason (INFERRED, see docs/archive/ARM9_A0_RESULTS_20261205.md section 8):
   - Luma's own exception dump is at 0x25000000 (arm9_exception_handlers.c FINAL_BUFFER, exceptions.c detectAndProcessExceptionDumps) and
     survives the same MCU reboot (bit 2). It can be up to 0x180000 + 0x2000 bytes long (ARM9 memory dump), so it ends below 0x25182000.
   - 0x25F00000 is 15 MB above it, inside FCRAM of both O3DS (0x20000000-0x27FFFFFF) and N3DS, inside Luma's payload MPU region 5 (0x20000000, 128 MB).
   - The payload is read to 0x20001000 (firm.c line 43), NATIVE_FIRM follows it; the module loader stages at 0x22000000-0x23FFFFFF. None reaches 0x25F00000. */
#define WD_TRIP_ADDR     0x25F00000u
#define WD_TRIP_MAGIC0   0x57445450u     /* "WDTP", not Luma's 0xDEADC0DE */
#define WD_TRIP_MAGIC1   0x54524950u     /* "TRIP", not Luma's 0xDEADCAFE */
#define WD_TRIP_VERSION  1u

typedef struct
{
    u32 magic0, magic1, version, sum;       //sum: wdTripSum over the words after these four; the magics are written last
    u32 lastValue;                          //last heartbeat byte (2..255)
    u32 armedAt, lastChange, tripAt;        //time, in timer 2 ticks since the hook started
    u32 limit, changes, raw, pxiSync;       //limit in ticks; byte changes while armed; byte at the trip; whole PXI_SYNC word at the trip
    u32 tripNo, pad[3];
    WdLive live;                            //copy of the live snapshot (the WdWd inside is the same state)
} WdTrip;

static inline __attribute__((always_inline)) u32 wdTripSum(const volatile u32 *w, u32 words)
{
    u32 s = 0x57445453u;
    for(u32 i = 0; i < words; i++) s = ((s << 5) | (s >> 27)) ^ w[i];
    return s;
}

#define WD_PXI_SAMPLE_TICK 100u         //timer tick (10 ms each) of the second PXI_SYNC sample = 1 s after the first IRQ

/* Model of the snapshot for the shared logger. */
static inline void wdLiveToMpu(const WdLive *l, WdMpu *m)
{
    for(u32 i = 0; i < 8; i++) { m->reg[i] = l->reg[i]; m->writes[i] = 0; }
    m->dCache = l->dCache; m->iCache = l->iCache; m->dBuf = l->dBuf;
    m->apD = l->apD; m->apI = l->apI; m->apDStd = l->apDStd; m->apIStd = l->apIStd;
    m->ctrl = l->ctrl;
    m->have = 0xFFFFu;
}

/* Can region i be repurposed (for one uncached AXI WRAM mailbox line) with the least harm?
   -2: the region is disabled (free to use). >= 0: the region is enabled and lies completely inside the lower-numbered enabled region j,
   so it only overrides j's attributes (the ARM946E-S gives the higher number priority); dropping it leaves the range mapped by j with
   j's attributes. -1: it covers addresses no other region maps, so repurposing it would unmap them. The result says nothing about what
   the override protects (e.g. privileged-only vs user): the log has the access fields. */
static inline int wdMpuRepurpose(const WdMpu *m, u32 i)
{
    if(i > 7 || !(m->have & WD_HAVE_REG(i))) return -1;
    u32 base, lg, en;
    wdMpuRegion(m->reg[i], &base, &lg, &en);
    if(!en) return -2;
    if(lg < 12 || lg > 32) return -1;
    u32 last = base + (lg >= 32 ? 0xFFFFFFFFu : ((1u << lg) - 1u));   //inclusive
    for(int j = (int)i - 1; j >= 0; j--)
    {
        if(!(m->have & WD_HAVE_REG((u32)j))) continue;
        u32 b2, l2, e2;
        wdMpuRegion(m->reg[j], &b2, &l2, &e2);
        if(!e2 || l2 < 12 || l2 > 32) continue;
        u32 last2 = b2 + (l2 >= 32 ? 0xFFFFFFFFu : ((1u << l2) - 1u));
        if(b2 <= base && last2 >= last) return j;
    }
    return -1;
}
