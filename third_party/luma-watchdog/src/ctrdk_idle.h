/* ctrdk-loader (GPLv3). Part of the modified Luma3DS build in third_party/luma-watchdog: MODIFIED VERSION, NOT the
   original Luma3DS; do not report problems with it to the Luma3DS authors. See LICENSE-GPLv3.

   Kernel9 idle loop hook planner (pure; include after wdprobe_arm.h and wdprobe_a0.h, which define u32/bool and the
   instruction helpers; the host self-test compiles this same file).

   The idle loop of Kernel9 waits with WFI (mcr p15,0,rX,c7,c0,4). The A0 survey finds these words and checks for a
   short backward branch around them. The hook is the same mechanism as the IRQ hook (absolute jump, never a B,
   because ITCM is 100 MB away from Kernel9): two words at the hook entry become "ldr pc,[pc,#-4]" + the address of
   the ITCM stub. The two displaced words run in an ITCM trampoline after the stub, followed by a jump back.

   Windows (the two words that get displaced):
     0  (WFI, next)    next is PC independent. Entry = WFI address. Return = WFI + 8.
     1  (WFI, B next)  next is an unconditional B: the trampoline jumps to its target (no return jump).
     2  (prev, WFI)    prev is PC independent. Entry = WFI - 4. Return = WFI + 4.
   Site choice: exactly one WFI with a loop around it, or, when several have one, exactly one that is a tight self-loop
   ("wfi; b wfi": an unconditional B right after the WFI that jumps back to it or up to 2 words before it; first real A0
   dry boot: Kernel9 idle thread at 0x08006B40, while the second WFI at 0x0800A100 sits in a sleep path). Nothing else in
   the image may jump to the second displaced word.
   Everything is computed on the Kernel9 image and checked; nothing is written by the planner. */
#pragma once

#define CTRDK_WFI_MASK 0xFFFF0FFFu
#define CTRDK_WFI_VAL  0xEE070F90u      /* mcr p15,0,rX,c7,c0,4 (cond AL), Rt in bits 15:12 */

typedef struct {
    u32 site;           /* address of the WFI word */
    u32 entry;          /* address of the first overwritten word */
    u32 window;         /* 0, 1, 2 (see above) */
    u32 nt[8];          /* trampoline words */
    u32 ntWords;
    u32 e0, e1;         /* the two words written at 'entry' */
    u32 returnTarget;   /* where the trampoline ends */
    u32 nWfi, nLoop;    /* WFI words found, and how many have a loop around them */
    u32 nTight;         /* WFI words that are a tight self-loop (wfi; b wfi) */
    u32 chosenTight;    /* 1 = the chosen WFI is a tight self-loop */
    u32 wfiWord;
} CtrdkIdlePlan;

static inline bool ctrdkIsWfi(u32 w) { return (w & CTRDK_WFI_MASK) == CTRDK_WFI_VAL && ((w >> 12) & 15) != 15; }

/* 0 = plan filled. -1 no WFI with a loop, -2 several with a loop and not exactly one tight self-loop, -3 no usable window, -4 the second displaced word is a
   jump target, -5 decode-back mismatch. 'reject' (may be NULL) gets a bit mask of the windows that were refused. */
static inline int ctrdkPlanIdle(const u32 *img, u32 base, u32 sizeBytes, u32 tAddr, u32 stubAddr, CtrdkIdlePlan *p, u32 *reject)
{
    u32 n = sizeBytes / 4, rej = 0, idx = 0, loops = 0, total = 0, tights = 0, tightIdx = 0;
    for(u32 i = 0; i < n; i++)
    {
        if(!ctrdkIsWfi(img[i])) continue;
        total++;
        if(wdLoopAround(img, base, n, i, 8)) { loops++; idx = i; }
        if(wdTightIdle(img, base, n, i)) { tights++; tightIdx = i; }
    }
    p->nWfi = total;
    p->nLoop = loops;
    p->nTight = tights;
    p->chosenTight = 0;
    if(reject) *reject = 0;
    if(loops == 0) return -1;
    if(loops > 1)
    {
        if(tights != 1) return -2;
        idx = tightIdx;
    }
    p->chosenTight = wdTightIdle(img, base, n, idx) ? 1 : 0;

    p->site = base + 4 * idx;
    p->wfiWord = img[idx];
    p->e0 = WD_LDR_PC_PCM4;
    p->e1 = stubAddr;
    u32 nbr, nlit, lit;
    int refused = 0;

    /* window 0 / 1: (WFI, next) */
    if(idx + 2 < n)
    {
        u32 next = img[idx + 1], t;
        wdCountRefs(img, base, sizeBytes, p->site + 4, &nbr, &nlit);
        if(nbr != 0 || nlit != 0) { refused = 1; rej |= 1u << 4; }
        else if(wdPcIndependent(next))
        {
            p->window = 0; p->entry = p->site; p->ntWords = 4;
            p->nt[0] = p->wfiWord; p->nt[1] = next; p->nt[2] = WD_LDR_PC_PCM4; p->nt[3] = p->site + 8;
            p->returnTarget = p->site + 8;
            if(!wdDecodeLdrPcLiteralAddr(tAddr + 8, p->nt[2], &lit) || lit != tAddr + 12) return -5;
            if(reject) *reject = rej;
            return 0;
        }
        else if((next >> 24) == 0xEA && wdDecodeB(p->site + 4, next, &t))
        {
            p->window = 1; p->entry = p->site; p->ntWords = 3;
            p->nt[0] = p->wfiWord; p->nt[1] = WD_LDR_PC_PCM4; p->nt[2] = t;
            p->returnTarget = t;
            if(!wdDecodeLdrPcLiteralAddr(tAddr + 4, p->nt[1], &lit) || lit != tAddr + 8) return -5;
            if(reject) *reject = rej;
            return 0;
        }
        else rej |= 3u;
    }

    /* window 2: (prev, WFI) */
    if(idx >= 1)
    {
        u32 prev = img[idx - 1];
        wdCountRefs(img, base, sizeBytes, p->site, &nbr, &nlit);
        if(nbr != 0 || nlit != 0) { refused = 1; rej |= 1u << 5; }
        else if(wdPcIndependent(prev))
        {
            p->window = 2; p->entry = p->site - 4; p->ntWords = 4;
            p->nt[0] = prev; p->nt[1] = p->wfiWord; p->nt[2] = WD_LDR_PC_PCM4; p->nt[3] = p->site + 4;
            p->returnTarget = p->site + 4;
            if(!wdDecodeLdrPcLiteralAddr(tAddr + 8, p->nt[2], &lit) || lit != tAddr + 12) return -5;
            if(reject) *reject = rej;
            return 0;
        }
        else rej |= 4u;
    }
    if(reject) *reject = rej;
    return refused ? -4 : -3;
}

/* Writes the hook (entry words into img, trampoline words into t[]). Plans again first; the caller passes the same
   arguments as for the dry-run plan. Returns the planner's result; writes nothing unless it is 0. */
static inline int ctrdkInstallIdle(u32 *img, u32 base, u32 sizeBytes, u32 *t, u32 tAddr, u32 stubAddr, CtrdkIdlePlan *p)
{
    int rc = ctrdkPlanIdle(img, base, sizeBytes, tAddr, stubAddr, p, 0);
    if(rc != 0) return rc;
    for(u32 i = 0; i < 8; i++) t[i] = i < p->ntWords ? p->nt[i] : 0;
    u32 ei = (p->entry - base) / 4;
    img[ei] = p->e0;
    img[ei + 1] = p->e1;
    return 0;
}
