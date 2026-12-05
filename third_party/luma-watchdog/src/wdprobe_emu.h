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

/* ctrdk-wd stage A0: ARM9 code emulator for the Kernel9 boot MPU setup. Included at the end of wdprobe_a0.h (needs
   WdMpu, WdMcr, wdMpuAbsorb, wdDecodeMcrP15, wdRotImm and the types u32, s32, bool). Read-only and host-testable.

   The MPU regions of Kernel9 are written in a loop from a table, so a backward walk from the MCR cannot resolve them.
   This runs the Kernel9 code on paper: every register has a "known" bit, values come only from immediates, image words
   and earlier known results. Unknown inputs give unknown outputs. Loads read the image or an overlay of earlier stores
   (the stack starts at a made up address). Stores to I/O, VRAM and FCRAM are dropped. A bl is skipped (r0-r3, r12 and lr
   become unknown). bx, mov pc and ldr pc are followed when the target register or loaded value is known (ARM state only).
   It stops at a bx or pc write with an unknown target, swi, a Thumb target, or the step limit.
   A conditional instruction with unknown flags stops wdEmuRun (WD_EMU_UNKCOND). wdEmuExplore then runs BOTH outcomes as
   two paths (copy of the whole state): at most WD_EMU_PATHS paths; a second fork at the same pc on one path, or no free
   path left, takes "condition false" (this leaves a polling loop, "bne loop"). Each path has its own WdMpu; the log shows the
   best leaf (most MPU values) and which regions all leaves agree on.
   Every "mcr p15" is recorded; the MPU ones also go into a WdMpu. It never writes to the image, touches no hardware. */

#include <string.h>

#define WD_EMU_OV      192
#define WD_EMU_MCRLOG  64
#define WD_EMU_SP      0xE0010000u
#define WD_EMU_PATHS   8
#define WD_EMU_FORKPC  16

enum { WD_EMU_RUNNING = 0, WD_EMU_STEPS, WD_EMU_OUTSIDE, WD_EMU_UNKCOND, WD_EMU_PCWRITE, WD_EMU_BX, WD_EMU_SWI, WD_EMU_NV };

typedef struct { u32 pc, crn, crm, opc2, rt, val, known; } WdEmuMcr;

typedef struct
{
    const u32 *img;
    u32 base, n;
    u32 r[16];
    u32 known;                             /* bit i: r[i] holds a value. r[15] = address of the next instruction */
    u32 psr, psrKnown;                     /* N Z C V in bits 31..28 */
    u32 ovA[WD_EMU_OV], ovV[WD_EMU_OV], ovK[WD_EMU_OV], ovN, ovLost;
    u32 steps, nBl, nMcr, nMcrMpu;
    int stop;
    u32 stopPc, stopWord;
    u32 force;                             /* 0 none; 1 = the next conditional instruction with unknown flags executes; 2 = it is skipped */
    u32 forkPc[WD_EMU_FORKPC], nFork;      /* pcs where this path forked (or was forced) */
    WdMpu *mpu;
    WdEmuMcr mcr[WD_EMU_MCRLOG];
} WdEmu;

static inline const char *wdEmuStopName(int s)
{
    switch(s)
    {
        case WD_EMU_STEPS: return "step limit";
        case WD_EMU_OUTSIDE: return "pc outside the image";
        case WD_EMU_UNKCOND: return "conditional on unknown flags";
        case WD_EMU_PCWRITE: return "write to pc";
        case WD_EMU_BX: return "bx";
        case WD_EMU_SWI: return "swi";
        case WD_EMU_NV: return "condition NV";
        default: return "running";
    }
}

static inline bool wdEmuRd32(const WdEmu *e, u32 a, u32 *v)
{
    a &= ~3u;
    for(u32 i = e->ovN; i-- > 0;)
        if(e->ovA[i] == a) { if(!e->ovK[i]) return false; *v = e->ovV[i]; return true; }
    if(a >= e->base && (a - e->base) / 4 < e->n) { *v = e->img[(a - e->base) / 4]; return true; }
    return false;
}

static inline void wdEmuWr32(WdEmu *e, u32 a, u32 v, u32 k)
{
    a &= ~3u;
    if(a >= 0x10000000u && a < 0xE0000000u) return;          //I/O, VRAM, AXI WRAM, FCRAM: not modelled
    for(u32 i = 0; i < e->ovN; i++)
        if(e->ovA[i] == a) { e->ovV[i] = v; e->ovK[i] = k; return; }
    if(e->ovN >= WD_EMU_OV) { e->ovLost++; return; }
    e->ovA[e->ovN] = a; e->ovV[e->ovN] = v; e->ovK[e->ovN] = k; e->ovN++;
}

static inline void wdEmuInit(WdEmu *e, const u32 *img, u32 base, u32 n, WdMpu *mpu)
{
    memset(e, 0, sizeof(*e));
    e->img = img; e->base = base; e->n = n; e->mpu = mpu;
    e->r[13] = WD_EMU_SP; e->known = 1u << 13;
}

static inline bool wdEmuReg(const WdEmu *e, u32 i, u32 pc, u32 *v)
{
    if(i == 15) { *v = pc + 8; return true; }
    if(!((e->known >> i) & 1)) return false;
    *v = e->r[i];
    return true;
}

static inline void wdEmuSet(WdEmu *e, u32 i, u32 v, bool k)
{
    if(i > 14) return;
    e->r[i] = v;
    if(k) e->known |= 1u << i; else e->known &= ~(1u << i);
}

static inline void wdEmuCall(WdEmu *e)
{
    e->nBl++;
    for(u32 i = 0; i < 4; i++) wdEmuSet(e, i, 0, false);
    wdEmuSet(e, 12, 0, false);
    wdEmuSet(e, 14, 0, false);
}

/* Shift rm by 'type' (0 lsl, 1 lsr, 2 asr, 3 ror). 'imm': the amount is an immediate (the 0 amounts of the encoding then
   mean 32 or rrx). Carry in/out as 0/1; *ck = carry out known. */
static inline u32 wdEmuShift(u32 rm, u32 type, u32 amt, bool imm, u32 cin, bool cinK, u32 *cout, bool *ck)
{
    *ck = cinK;
    *cout = cin;
    switch(type)
    {
        case 0:
            if(amt == 0) return rm;
            *ck = true;
            if(amt < 32) { *cout = (rm >> (32 - amt)) & 1; return rm << amt; }
            *cout = amt == 32 ? (rm & 1) : 0;
            return 0;
        case 1:
            if(imm && amt == 0) amt = 32;
            if(amt == 0) return rm;
            *ck = true;
            if(amt < 32) { *cout = (rm >> (amt - 1)) & 1; return rm >> amt; }
            *cout = amt == 32 ? (rm >> 31) : 0;
            return 0;
        case 2:
            if(imm && amt == 0) amt = 32;
            if(amt == 0) return rm;
            *ck = true;
            if(amt < 32) { *cout = (rm >> (amt - 1)) & 1; return (u32)(((s32)rm) >> amt); }
            *cout = rm >> 31;
            return (u32)(((s32)rm) >> 31);
        default:
            if(imm && amt == 0) { *cout = rm & 1; return (cin << 31) | (rm >> 1); }
            if(amt == 0) return rm;
            *ck = true;
            amt &= 31;
            if(amt == 0) { *cout = rm >> 31; return rm; }
            *cout = (rm >> (amt - 1)) & 1;
            return (rm >> amt) | (rm << (32 - amt));
    }
}

/* Runs from startPc for at most maxSteps instructions. The reason it stopped is in e->stop, the address in e->stopPc. */
static inline void wdEmuRun(WdEmu *e, u32 startPc, u32 maxSteps)
{
    e->r[15] = startPc;
    e->stop = WD_EMU_RUNNING;
    while(e->stop == WD_EMU_RUNNING)
    {
        u32 pc = e->r[15];
        if(e->steps >= maxSteps) { e->stop = WD_EMU_STEPS; break; }
        if(pc < e->base || (pc & 3) || (pc - e->base) / 4 >= e->n) { e->stop = WD_EMU_OUTSIDE; break; }
        u32 w = e->img[(pc - e->base) / 4];
        e->steps++;
        e->stopPc = pc;
        e->r[15] = pc + 4;

        u32 cond = w >> 28;
        if(cond == 15) { e->stop = WD_EMU_NV; break; }
        if(cond != 14)
        {
            u32 ok;
            if(e->force) { ok = e->force == 1; e->force = 0; }
            else if(!e->psrKnown) { e->stop = WD_EMU_UNKCOND; e->stopWord = w; break; }
            else
            {
                u32 N = (e->psr >> 31) & 1, Z = (e->psr >> 30) & 1, C = (e->psr >> 29) & 1, V = (e->psr >> 28) & 1;
                switch(cond >> 1)
                {
                    case 0: ok = Z; break;
                    case 1: ok = C; break;
                    case 2: ok = N; break;
                    case 3: ok = V; break;
                    case 4: ok = C && !Z; break;
                    case 5: ok = N == V; break;
                    default: ok = N == V && !Z; break;
                }
                if(cond & 1) ok = !ok;
            }
            if(!ok) continue;
        }

        u32 cls = (w >> 26) & 3;
        if(cls == 0)
        {
            u32 op = (w >> 21) & 15, s = (w >> 20) & 1, isImm = (w >> 25) & 1, rn = (w >> 16) & 15, rd = (w >> 12) & 15;
            if(!isImm && (w & 0x90) == 0x90)               //multiply, swap, halfword and double word transfers
            {
                if((w & 0x0FC000F0u) == 0x00000090u)
                {
                    u32 rm = 0, rs = 0, ra = 0, mrd = (w >> 16) & 15, mrn = (w >> 12) & 15;
                    bool k = wdEmuReg(e, w & 15, pc, &rm) && wdEmuReg(e, (w >> 8) & 15, pc, &rs) && ((w & 0x00200000u) == 0 || wdEmuReg(e, mrn, pc, &ra));
                    wdEmuSet(e, mrd, k ? rm * rs + ra : 0, k);
                    if(s) e->psrKnown = 0;
                }
                else if((w & 0x0F8000F0u) == 0x00800090u) { wdEmuSet(e, (w >> 16) & 15, 0, false); wdEmuSet(e, rd, 0, false); if(s) e->psrKnown = 0; }
                else if((w & 0x0FB000F0u) == 0x01000090u) wdEmuSet(e, rd, 0, false);
                else if(((w >> 20) & 1) || ((w >> 5) & 3) == 2)
                {
                    wdEmuSet(e, rd, 0, false);
                    if(((w >> 5) & 3) == 2 && !((w >> 20) & 1)) wdEmuSet(e, rd + 1, 0, false);   //ldrd
                }
                continue;
            }
            if(op >= 8 && op <= 11 && !s)                  //misc: mrs, msr, bx, blx, clz, saturating
            {
                if((w & 0x0FFFFFF0u) == 0x012FFF10u)       //bx rm: followed when rm is known and the target is ARM state
                {
                    u32 t = 0;
                    if(wdEmuReg(e, w & 15, pc, &t) && !(t & 3)) { e->r[15] = t; continue; }
                    e->stop = WD_EMU_BX; e->stopWord = w; break;
                }
                if((w & 0x0FFFFFF0u) == 0x012FFF30u) { wdEmuCall(e); continue; }
                if((w & 0x0FBF0FFFu) == 0x010F0000u || (w & 0x0FFF0FF0u) == 0x016F0F10u || (w & 0x0F900FF0u) == 0x01000050u) wdEmuSet(e, rd, 0, false);
                else if((w & 0x0DB0F000u) == 0x0120F000u) e->psrKnown = 0;
                continue;
            }

            //operand 2
            u32 b = 0, cOut = 0, rmv = 0, rsv = 0, cIn = (e->psr >> 29) & 1;
            bool bk, cK = e->psrKnown != 0;
            if(isImm)
            {
                u32 rot = ((w >> 8) & 15) * 2;
                b = wdRotImm(w);
                bk = true;
                cOut = rot == 0 ? cIn : (b >> 31);
                cK = rot == 0 ? cK : true;
            }
            else
            {
                bool byReg = (w >> 4) & 1;
                bk = wdEmuReg(e, w & 15, pc, &rmv);
                if(byReg) bk = bk && wdEmuReg(e, (w >> 8) & 15, pc, &rsv);
                if(bk && !byReg && ((w >> 5) & 3) == 3 && ((w >> 7) & 31) == 0 && !cK) bk = false;       //rrx needs the carry flag
                if(bk) b = wdEmuShift(rmv, (w >> 5) & 3, byReg ? (rsv & 255) : ((w >> 7) & 31), !byReg, cIn, cK, &cOut, &cK);
                else cK = false;
            }
            u32 a = 0, res = 0, cf = 0, vf = 0;
            bool ak = true, arith = false;
            if(op != 13 && op != 15) ak = wdEmuReg(e, rn, pc, &a);
            bool needC = op == 5 || op == 6 || op == 7;
            bool inK = ak && bk && (!needC || e->psrKnown);
            if(inK)
            {
                switch(op)
                {
                    case 0: case 8: res = a & b; break;
                    case 1: case 9: res = a ^ b; break;
                    case 2: case 10: arith = true; res = a - b; cf = a >= b; vf = ((a ^ b) & (a ^ res)) >> 31; break;
                    case 3: arith = true; res = b - a; cf = b >= a; vf = ((a ^ b) & (b ^ res)) >> 31; break;
                    case 4: case 11: arith = true; res = a + b; cf = res < b; vf = (~(a ^ b) & (a ^ res)) >> 31; break;
                    case 5: { arith = true; u32 t = a + b, c1 = t < b; res = t + cIn; cf = c1 | (res < t); vf = (~(a ^ b) & (a ^ res)) >> 31; break; }
                    case 6: { arith = true; u32 nb = ~b, t = a + nb, c1 = t < nb; res = t + cIn; cf = c1 | (res < t); vf = ((a ^ b) & (a ^ res)) >> 31; break; }
                    case 7: { arith = true; u32 na = ~a, t = b + na, c1 = t < na; res = t + cIn; cf = c1 | (res < t); vf = ((a ^ b) & (b ^ res)) >> 31; break; }
                    case 12: res = a | b; break;
                    case 13: res = b; break;
                    case 14: res = a & ~b; break;
                    default: res = ~b; break;
                }
            }
            if(s)
            {
                if(inK && arith) { e->psr = (res & 0x80000000u) | ((u32)(res == 0) << 30) | (cf << 29) | (vf << 28); e->psrKnown = 1; }
                else if(inK && cK && e->psrKnown) e->psr = (res & 0x80000000u) | ((u32)(res == 0) << 30) | (cOut << 29) | (e->psr & 0x10000000u);
                else e->psrKnown = 0;
            }
            if(op >= 8 && op <= 11) continue;
            if(rd == 15)                                   //mov pc, rX and the like: followed when known (no S bit, ARM state)
            {
                if(inK && !s && !(res & 3)) { e->r[15] = res; continue; }
                e->stop = WD_EMU_PCWRITE; e->stopWord = w; break;
            }
            wdEmuSet(e, rd, res, inK);
        }
        else if(cls == 1)                                  //ldr, str, ldrb, strb
        {
            u32 L = (w >> 20) & 1, B = (w >> 22) & 1, U = (w >> 23) & 1, P = (w >> 24) & 1, Wb = (w >> 21) & 1, rn = (w >> 16) & 15, rd = (w >> 12) & 15;
            u32 base = 0, off = 0, dummyC = 0;
            bool bk = wdEmuReg(e, rn, pc, &base), ok = true, ck;
            if(!((w >> 25) & 1)) off = w & 0xFFF;
            else
            {
                u32 rmv = 0;
                if((w & 0x10) || !wdEmuReg(e, w & 15, pc, &rmv)) ok = false;
                else off = wdEmuShift(rmv, (w >> 5) & 3, (w >> 7) & 31, true, 0, false, &dummyC, &ck);
            }
            bool ak = bk && ok;
            u32 off2 = U ? base + off : base - off;
            u32 addr = P ? off2 : base;
            if(L)
            {
                u32 val = 0;
                bool vk = false;
                if(ak && (B || (addr & 3) == 0) && wdEmuRd32(e, addr, &val))
                {
                    vk = true;
                    if(B) val = (val >> (8 * (addr & 3))) & 0xFF;
                }
                if(rd == 15)                               //ldr pc, [..]: followed when the loaded word is known and an ARM address
                {
                    if(vk && !B && !(val & 3)) { e->r[15] = val; if((Wb || !P) && rn != 15 && rn != rd) wdEmuSet(e, rn, off2, ak); continue; }
                    e->stop = WD_EMU_PCWRITE; e->stopWord = w; break;
                }
                wdEmuSet(e, rd, val, vk);
            }
            else if(ak)
            {
                u32 sv = 0;
                bool sk = wdEmuReg(e, rd, pc, &sv);
                if(B)
                {
                    u32 old = 0, sh = 8 * (addr & 3);
                    bool okOld = wdEmuRd32(e, addr, &old);
                    wdEmuWr32(e, addr, (old & ~(0xFFu << sh)) | ((sv & 0xFF) << sh), sk && okOld);
                }
                else if((addr & 3) == 0) wdEmuWr32(e, addr, sv, sk);
            }
            if((Wb || !P) && rn != 15 && !(L && rd == rn)) wdEmuSet(e, rn, off2, ak);
        }
        else if(cls == 2)
        {
            if(((w >> 25) & 7) == 5)                       //b, bl
            {
                if((w >> 24) & 1) wdEmuCall(e);
                else e->r[15] = pc + 8 + (u32)(((s32)(w << 8)) >> 6);
            }
            else if(((w >> 25) & 7) == 4)                  //ldm, stm
            {
                u32 P = (w >> 24) & 1, U = (w >> 23) & 1, Wb = (w >> 21) & 1, L = (w >> 20) & 1, rn = (w >> 16) & 15, list = w & 0xFFFF, cnt = 0, base = 0;
                for(u32 i = 0; i < 16; i++) cnt += (list >> i) & 1;
                bool bk = wdEmuReg(e, rn, pc, &base);
                u32 a = U ? (P ? base + 4 : base) : (P ? base - 4 * cnt : base - 4 * cnt + 4);
                if(L && ((list >> 15) & 1)) { e->stop = WD_EMU_PCWRITE; e->stopWord = w; break; }
                for(u32 i = 0; i < 16; i++)
                {
                    if(!((list >> i) & 1)) continue;
                    u32 v = 0;
                    if(L) { bool k = bk && wdEmuRd32(e, a, &v); wdEmuSet(e, i, v, k); }
                    else if(bk) { bool k = wdEmuReg(e, i, pc, &v); wdEmuWr32(e, a, v, k); }
                    a += 4;
                }
                if(Wb && rn != 15) wdEmuSet(e, rn, U ? base + 4 * cnt : base - 4 * cnt, bk);
            }
        }
        else
        {
            if(((w >> 24) & 15) == 15) { e->stop = WD_EMU_SWI; e->stopWord = w; break; }
            if((w & 0x0F000F10u) == 0x0E000F10u)           //mcr / mrc p15
            {
                u32 rt = (w >> 12) & 15;
                if((w >> 20) & 1) { wdEmuSet(e, rt, 0, false); continue; }
                WdMcr c;
                if(!wdDecodeMcrP15((w & 0x0FFFFFFFu) | 0xE0000000u, &c)) continue;
                u32 v = 0;
                bool k = wdEmuReg(e, rt, pc, &v);
                if(e->nMcr < WD_EMU_MCRLOG)
                {
                    WdEmuMcr *m = &e->mcr[e->nMcr];
                    m->pc = pc; m->crn = c.crn; m->crm = c.crm; m->opc2 = c.opc2; m->rt = rt; m->val = k ? v : 0; m->known = k;
                }
                e->nMcr++;
                if(k && e->mpu && wdMpuAbsorb(e->mpu, &c, v)) e->nMcrMpu++;
            }
        }
    }
}

/* ---- exploring both outcomes of a conditional on unknown flags ---- */

typedef struct { WdEmu e; WdMpu m; } WdEmuPath;

typedef struct
{
    WdEmuPath p[WD_EMU_PATHS];
    u32 n;                                 /* paths in use (all of them end as leaves) */
    u32 forks;                             /* real forks */
    u32 forced;                            /* unknown conditionals that were forced to "false" (repeat at the same pc, or no path free) */
    u32 best;                              /* index of the leaf with the most MPU values */
    u32 agreeMask, conflictMask;           /* regions 0-7: all leaves that wrote it agree / at least two disagree */
} WdEmuTree;

static inline bool wdEmuSeenFork(const WdEmu *e, u32 pc)
{
    for(u32 i = 0; i < e->nFork && i < WD_EMU_FORKPC; i++) if(e->forkPc[i] == pc) return true;
    return false;
}

/* Runs the tree from startPc; every path gets at most maxSteps instructions. Path 0 is the "condition false" side of every
   fork it makes, the new path is the "condition true" side. */
static inline void wdEmuExplore(WdEmuTree *t, const u32 *img, u32 base, u32 n, u32 startPc, u32 maxSteps)
{
    memset(t, 0, sizeof(*t));
    t->n = 1;
    wdEmuInit(&t->p[0].e, img, base, n, &t->p[0].m);
    u32 pcs[WD_EMU_PATHS];
    pcs[0] = startPc;
    for(u32 i = 0; i < t->n; i++)
    {
        WdEmuPath *pp = &t->p[i];
        u32 pc = pcs[i];
        for(u32 guard = 0; guard < 4 * WD_EMU_FORKPC + 8; guard++)
        {
            wdEmuRun(&pp->e, pc, maxSteps);
            if(pp->e.stop != WD_EMU_UNKCOND) break;
            pc = pp->e.stopPc;
            pp->e.steps--;                 //the instruction runs again
            bool seen = wdEmuSeenFork(&pp->e, pc);
            if(!seen && pp->e.nFork < WD_EMU_FORKPC) pp->e.forkPc[pp->e.nFork++] = pc;
            if(seen || pp->e.nFork >= WD_EMU_FORKPC || t->n >= WD_EMU_PATHS) { pp->e.force = 2; t->forced++; continue; }
            WdEmuPath *np = &t->p[t->n];
            *np = *pp;                     //copy of the whole state, including the fork list
            np->e.mpu = &np->m;
            np->e.force = 1;
            pcs[t->n] = pc;
            t->n++;
            t->forks++;
            pp->e.force = 2;
        }
    }
    u32 bestVal = 0;
    for(u32 i = 0; i < t->n; i++)
        if(t->p[i].e.nMcrMpu > bestVal) { bestVal = t->p[i].e.nMcrMpu; t->best = i; }
    for(u32 r = 0; r < 8; r++)
    {
        bool have = false, same = true;
        u32 v = 0;
        for(u32 i = 0; i < t->n; i++)
        {
            const WdMpu *m = &t->p[i].m;
            if(!(m->have & WD_HAVE_REG(r))) continue;
            if(!have) { have = true; v = m->reg[r]; }
            else if(m->reg[r] != v) same = false;
        }
        if(have) { if(same) t->agreeMask |= 1u << r; else t->conflictMask |= 1u << r; }
    }
}
