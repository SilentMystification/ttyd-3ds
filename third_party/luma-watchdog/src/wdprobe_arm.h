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

/* ctrdk-wd S3: pure ARM-instruction helpers for the Kernel9 IRQ hook. No Luma dependency except the types
   u32, s32 and bool, so the host self-test (third_party/luma-watchdog/selftest) compiles this same file.
   build.sh copies it to arm9/source/ of the Luma checkout.

   Why not "b trampoline" at the store site: the Kernel9 store site is at 0x08007B84, the trampoline is in
   ITCM at 0x01FF8xxx. An ARM B reaches only +-32 MB (24-bit word offset); the distance here is about 100 MB.
   The 24-bit field wrapped and the branch landed exactly 0x08000000 away from the target (first console
   test: PC 0x09FF8DA0 instead of 0x01FF8DA0). wdEncodeB refuses such a branch. The hook is therefore placed
   at the Kernel9 IRQ handler entry: its first two words become "ldr pc, [pc, #-4]" + the absolute address of
   the ITCM stub, which reaches every address. The two displaced words run in the trampoline. The store
   site itself is not modified (it keeps Luma's normalised form). */

#define WD_LDR_PC_PCM4   0xE51FF004u   /* ldr pc, [pc, #-4]: jumps to the word that follows it */

/* ---- branch ---- */

/* B at 'site' to 'target'. 0 = ok, -1 = out of range (+-32 MB), -2 = not word aligned. */
static inline int wdEncodeB(u32 site, u32 target, u32 *word)
{
    if(((site | target) & 3) != 0) return -2;
    s32 d = (s32)(target - (site + 8));
    if(d < -0x2000000 || d > 0x1FFFFFC) return -1;
    *word = 0xEA000000u | (((u32)d >> 2) & 0x00FFFFFFu);
    return 0;
}

/* Target of the B/BL word 'w' located at 'site'. false if w is no B/BL. */
static inline bool wdDecodeB(u32 site, u32 w, u32 *target)
{
    if((w & 0x0E000000u) != 0x0A000000u) return false;
    s32 d = ((s32)(w << 8)) >> 6;
    *target = site + 8 + (u32)d;
    return true;
}

/* "ldr pc, [pc, #+-imm]" at 'at': address of the literal word the jump reads. false if w is not that form. */
static inline bool wdDecodeLdrPcLiteralAddr(u32 at, u32 w, u32 *litAddr)
{
    if((w & 0x0F7FF000u) != 0x051FF000u) return false;
    u32 imm = w & 0xFFF;
    *litAddr = (w & (1u << 23)) ? at + 8 + imm : at + 8 - imm;
    return true;
}

/* ---- single data transfer (STR/LDR) ---- */

typedef struct {
    bool valid;     /* word is STR/STRB/LDR/LDRB (class 01x) */
    bool load, byte, pre, up, wb, immForm;
    u32  rd, rn, imm, rm;
} WdMemOp;

static inline WdMemOp wdDecodeMemOp(u32 w)
{
    WdMemOp m = {0};
    if((w & 0x0C000000u) != 0x04000000u) return m;
    m.valid = true;
    m.load = (w >> 20) & 1;
    m.byte = (w >> 22) & 1;
    m.pre = (w >> 24) & 1;
    m.up = (w >> 23) & 1;
    m.wb = (w >> 21) & 1;
    m.immForm = !((w >> 25) & 1);
    m.rn = (w >> 16) & 0xF;
    m.rd = (w >> 12) & 0xF;
    m.imm = w & 0xFFF;
    m.rm = w & 0xF;
    return m;
}

/* Rebuild the word from the decoded fields (immediate form only). The self-test uses it to prove the decode. */
static inline u32 wdEncodeMemOpImm(const WdMemOp *m, u32 cond)
{
    return (cond << 28) | 0x04000000u | (m->pre ? 1u << 24 : 0) | (m->up ? 1u << 23 : 0) | (m->byte ? 1u << 22 : 0)
         | (m->wb ? 1u << 21 : 0) | (m->load ? 1u << 20 : 0) | (m->rn << 16) | (m->rd << 12) | m->imm;
}

/* Effective address, and base register value after the access, for base value 'rnVal' (immediate form). */
static inline u32 wdMemOpAddr(const WdMemOp *m, u32 rnVal, u32 *rnAfter)
{
    u32 off = m->up ? m->imm : (u32)(-(s32)m->imm);
    u32 addr = m->pre ? rnVal + off : rnVal;
    *rnAfter = (m->wb || !m->pre) ? rnVal + off : rnVal;
    return addr;
}

/* true if the word does not read or write the PC and is not a branch, so it runs unchanged at another
   address. Conservative: rejects what it cannot classify (coprocessor, SWI, cond 0xF, branches, bx). */
static inline bool wdPcIndependent(u32 w)
{
    if((w >> 28) == 0xF) return false;
    u32 rn = (w >> 16) & 0xF, rd = (w >> 12) & 0xF, rs = (w >> 8) & 0xF, rm = w & 0xF;
    switch((w >> 25) & 7)
    {
        case 0: //data processing (register), multiply, halfword transfer, bx: every register field != PC
            return rn != 15 && rd != 15 && rs != 15 && rm != 15;
        case 1: //data processing, immediate
        case 2: //single data transfer, immediate offset
            return rn != 15 && rd != 15;
        case 3: //single data transfer, register offset (bit 4 set = undefined space: reject)
            return !(w & 0x10u) && rn != 15 && rd != 15 && rm != 15;
        case 4: //LDM/STM: base not PC, PC not in the list
            return rn != 15 && !((w >> 15) & 1);
        default: //5 branch, 6 coprocessor transfer, 7 coprocessor / SWI
            return false;
    }
}

/* ---- locating the Kernel9 IRQ handler ---- */

/* Value Kernel9 loads into rD before the store at word index siteIdx of the image (base = runtime address of
   word 0): looks backwards for "ldr rD, [pc, #+-imm]" (literal pool) or "add/sub rD, pc, #imm". 0 if not found
   or the result is not a word-aligned address inside the image with 8 bytes to spare. */
static inline u32 wdFindHandler(const u32 *img, u32 base, u32 sizeBytes, u32 siteIdx, u32 rD)
{
    u32 lo = siteIdx > 96 ? siteIdx - 96 : 0, h = 0;
    for(u32 i = siteIdx; i-- > lo; )
    {
        u32 w = img[i], at = base + 4 * i;
        if((w & 0x0E000000u) == 0x0A000000u) break;     //crossed a branch: another basic block
        if(((w >> 12) & 0xF) != rD) continue;
        if((w & 0xFF7F0000u) != 0xE51F0000u && (w & 0xFFFF0000u) != 0xE28F0000u && (w & 0xFFFF0000u) != 0xE24F0000u)
        {
            //Another instruction with Rd == rD. Stores and compares/tests do not write rD, skip them; anything else
            //(mov, add rD, rD, ..., ldr rD, [rX], ...) changes rD after or instead of the literal: give up.
            u32 cls = (w >> 26) & 3, op = (w >> 21) & 0xF;
            bool store = cls == 1 && !((w >> 20) & 1);
            bool mulOrHalf = !((w >> 25) & 1) && (w & 0x90u) == 0x90u;     //not data processing
            bool cmp = cls == 0 && !mulOrHalf && op >= 8 && op <= 11 && ((w >> 20) & 1);   //tst/teq/cmp/cmn
            if(store || cmp) continue;
            break;
        }
        if((w & 0xFF7F0000u) == 0xE51F0000u)            //ldr rD, [pc, #+-imm]
        {
            u32 imm = w & 0xFFF, lit = (w & (1u << 23)) ? at + 8 + imm : at + 8 - imm;
            if(lit < base || lit + 4 > base + sizeBytes || (lit & 3)) break;
            h = img[(lit - base) / 4];
            break;
        }
        if((w & 0xFFFF0000u) == 0xE28F0000u || (w & 0xFFFF0000u) == 0xE24F0000u)  //add/sub rD, pc, #imm
        {
            u32 imm = w & 0xFF, rot = ((w >> 8) & 0xF) * 2;
            if(rot != 0) imm = (imm >> rot) | (imm << (32 - rot));
            h = ((w & 0xFFFF0000u) == 0xE28F0000u) ? at + 8 + imm : at + 8 - imm;
            break;
        }
    }
    if(h == 0 || (h & 3) || h < base || h + 8 > base + sizeBytes) return 0;
    return h;
}

/* ---- hook at the handler entry ---- */

typedef struct {
    u32 handler;        /* K9 IRQ handler runtime address */
    u32 disp0, disp1;   /* the two displaced words */
    u32 entry0, entry1; /* what now stands at the handler: ldr pc,[pc,#-4] ; stub address */
    u32 entryTarget;    /* where the entry jump goes, decoded back from entry0 and the word it reads */
    u32 returnTarget;   /* where the trampoline's return jump goes, decoded back */
} WdHookInfo;

/* Trampoline layout (8 words; tAddr = runtime address of t):
     t[0], t[1]  the two displaced handler words, verbatim (PC independent, checked)
     t[2]        ldr pc, [pc, #-4]  -> reads t[3]
     t[3]        handler + 8
     t[4]        0
     t[5]        tAddr  (wdprobeIrqStub forwards every IRQ it does not consume with "ldr pc, [t + 20]")
     t[6], t[7]  0
   -1 handler outside the image, -2 displaced word not PC independent, -3 decode-back mismatch,
   -4 something else in the image jumps to handler + 4 (the second displaced word would be overwritten by the
   stub address). wdPlanHook only checks and fills 'nt' (8 words) and 'info': it NEVER writes the image. It is what
   the dry run calls. wdInstallAtHandler = wdPlan + the writes (img words + t), only if every check passes. */

/* How many B/BL words (any condition but 0xF) and how many literal words in the image point at 'target'. */
static inline void wdCountRefs(const u32 *img, u32 base, u32 sizeBytes, u32 target, u32 *branches, u32 *literals)
{
    u32 nb = 0, nl = 0;
    for(u32 i = 0; i < sizeBytes / 4; i++)
    {
        u32 w = img[i], at = base + 4 * i;
        if(w == target) nl++;
        u32 t;
        if((w >> 28) != 0xF && wdDecodeB(at, w, &t) && t == target) nb++;
    }
    *branches = nb;
    *literals = nl;
}

static inline int wdPlanHook(const u32 *img, u32 base, u32 sizeBytes, u32 handler,
                             u32 *nt, u32 tAddr, u32 stubAddr, WdHookInfo *info)
{
    if((handler & 3) || handler < base || handler + 8 > base + sizeBytes) return -1;
    u32 hi = (handler - base) / 4, w0 = img[hi], w1 = img[hi + 1];
    if(!wdPcIndependent(w0) || !wdPcIndependent(w1)) return -2;

    u32 nbr, nlit;
    wdCountRefs(img, base, sizeBytes, handler + 4, &nbr, &nlit);
    if(nbr != 0 || nlit != 0) return -4;

    nt[0] = w0; nt[1] = w1; nt[2] = WD_LDR_PC_PCM4; nt[3] = handler + 8; nt[4] = 0; nt[5] = tAddr; nt[6] = 0; nt[7] = 0;

    //Decode back what the CPU will do. Entry: ldr pc,[pc,#-4] at 'handler' reads the word at handler + 4,
    //which will hold stubAddr. Return: the ldr at t[2] reads t[3].
    u32 lit;
    if(!wdDecodeLdrPcLiteralAddr(handler, WD_LDR_PC_PCM4, &lit) || lit != handler + 4) return -3;
    if(!wdDecodeLdrPcLiteralAddr(tAddr + 8, nt[2], &lit) || lit != tAddr + 12 || nt[3] != handler + 8) return -3;

    if(info)
    {
        info->handler = handler; info->disp0 = w0; info->disp1 = w1;
        info->entry0 = WD_LDR_PC_PCM4; info->entry1 = stubAddr;
        info->entryTarget = stubAddr;      //the word the entry jump reads at handler + 4
        info->returnTarget = nt[3];
    }
    return 0;
}

static inline int wdInstallAtHandler(u32 *img, u32 base, u32 sizeBytes, u32 handler,
                                     u32 *t, u32 tAddr, u32 stubAddr, WdHookInfo *info)
{
    u32 nt[8];
    int rc = wdPlanHook(img, base, sizeBytes, handler, nt, tAddr, stubAddr, info);
    if(rc != 0) return rc;

    u32 hi = (handler - base) / 4;
    for(u32 i = 0; i < 8; i++) t[i] = nt[i];
    img[hi] = WD_LDR_PC_PCM4;
    img[hi + 1] = stubAddr;

    if(info)    //read back what was really written
    {
        info->entry0 = img[hi]; info->entry1 = img[hi + 1];
        info->entryTarget = img[(handler + 4 - base) / 4];
        info->returnTarget = t[3];
    }
    return 0;
}

/* ---- flag file mode ---- */

/* Content of sdmc:/luma/watchdog_probe. Returns 1 (ARM: patch) only if a whitespace separated word "arm"
   (any case) is present and no word "dry" is. Empty file, "dry", unknown text, a read failure: 0 (DRY RUN, log
   only, patch nothing). */
static inline int wdParseMode(const char *s, u32 len)
{
    int arm = 0, dry = 0;
    u32 i = 0;
    while(i < len)
    {
        while(i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n' || s[i] == 0)) i++;
        u32 st = i;
        while(i < len && !(s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n' || s[i] == 0)) i++;
        if(i - st == 3)
        {
            char a = s[st] | 0x20, b = s[st + 1] | 0x20, c = s[st + 2] | 0x20;
            if(a == 'a' && b == 'r' && c == 'm') arm = 1;
            if(a == 'd' && b == 'r' && c == 'y') dry = 1;
        }
    }
    return arm && !dry;
}
