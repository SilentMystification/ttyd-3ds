/* Host self-test for src/wdprobe_arm.h (GPLv3, part of the ctrdk-wd modification of Luma3DS).
   build.sh compiles and runs it before the Luma build; a failure stops the build.
   Values are the ones of the first console crash: store site 0x08007B84, original word 0xE5A05004
   (str r5, [r0, #4]!), ITCM trampoline 0x01FF8DA0, Kernel9 IRQ handler 0x08007700 (r5 in the dump). */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t u32;
typedef int32_t s32;

#include "../src/wdprobe_arm.h"
#include "../src/wdprobe_a0.h"

static int fails;
#define CHECK(c, ...) do { if(!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while(0)

#define SITE   0x08007B84u
#define TRAMP  0x01FF8DA0u
#define ORIG   0xE5A05004u
#define K9BASE 0x08006000u
#define HANDLER 0x08007700u
#define STUB   0x01FF8E40u

/* Emulator tests: a program shaped like the Kernel9 MPU setup (region table built in a loop with
   "str r1,[lr,r0,lsl#2]", read back, written with mcr), plus the instruction classes the emulator must get right. */
static WdEmu emuG;

static void testEmu(void)
{
    const u32 B = 0x08006000u;
    u32 p[32];
    memset(p, 0, sizeof(p));
    for(int i = 0; i < 32; i++) p[i] = 0xE1A00000u;
    p[0] = 0xE24DEC01u;      /* sub lr, sp, #0x100 */
    p[1] = 0xE3A00000u;      /* mov r0, #0 */
    p[2] = 0xE1A01600u;      /* mov r1, r0, lsl #12 */
    p[3] = 0xE381103Fu;      /* orr r1, r1, #0x3F */
    p[4] = 0xE78E1100u;      /* str r1, [lr, r0, lsl #2] */
    p[5] = 0xE2800001u;      /* add r0, r0, #1 */
    p[6] = 0xE3500008u;      /* cmp r0, #8 */
    p[7] = 0xBAFFFFF9u;      /* blt p[2] */
    p[8] = 0xE59E0000u;      /* ldr r0, [lr] */
    p[9] = 0xEE060F10u;      /* mcr p15,0,r0,c6,c0,0 */
    p[10] = 0xE59E0004u;     /* ldr r0, [lr, #4] */
    p[11] = 0xEE060F11u;     /* mcr c6,c1 */
    p[12] = 0xE59E001Cu;     /* ldr r0, [lr, #28] */
    p[13] = 0xEE060F17u;     /* mcr c6,c7 */
    p[14] = 0xE59F1010u;     /* ldr r1, [pc, #16] -> p[20] */
    p[15] = 0xEE021F10u;     /* mcr p15,0,r1,c2,c0,0 */
    p[16] = 0xE3A02033u;     /* mov r2, #0x33 */
    p[17] = 0xEE052F50u;     /* mcr p15,0,r2,c5,c0,2 */
    p[18] = 0xEE065F11u;     /* mcr p15,0,r5,c6,c1,0: r5 unknown, must not be recorded as a value */
    p[19] = 0xEAFFFFFEu;     /* b . */
    p[20] = 0x00000029u;
    WdMpu m;
    memset(&m, 0, sizeof(m));
    wdEmuInit(&emuG, p, B, 32, &m);
    wdEmuRun(&emuG, B, 400);
    CHECK(emuG.stop == WD_EMU_STEPS, "table program runs to the step limit, stop %d at 0x%08X", emuG.stop, emuG.stopPc);
    CHECK(emuG.nMcr == 6 && emuG.nMcrMpu == 5, "MCRs %u, MPU values %u", emuG.nMcr, emuG.nMcrMpu);
    CHECK(m.reg[0] == 0x3Fu && m.reg[1] == 0x103Fu && m.reg[7] == 0x703Fu, "regions from the table: 0x%X 0x%X 0x%X", m.reg[0], m.reg[1], m.reg[7]);
    CHECK((m.have & WD_HAVE_REG(2)) == 0 && m.writes[1] == 1, "region 2 not seen, region 1 written once (the unknown-register write is not counted)");
    CHECK(m.dCache == 0x29u && m.apD == 0x33u && (m.have & WD_HAVE_DC) && (m.have & WD_HAVE_APD), "c2 literal and c5 immediate");
    CHECK(emuG.mcr[0].pc == B + 36 && emuG.mcr[0].crn == 6 && emuG.mcr[0].known == 1 && emuG.mcr[5].known == 0, "MCR log: pc, crn, unknown flag");
    CHECK(emuG.stopPc == B + 76, "stopped at the b . (0x%08X)", emuG.stopPc);

    /* flags and conditions: subs sets Z, moveq / movne pick the branch; adc uses the carry of adds */
    u32 q[16];
    for(int i = 0; i < 16; i++) q[i] = 0xE1A00000u;
    q[0] = 0xE3A00003u;      /* mov r0, #3 */
    q[1] = 0xE2500003u;      /* subs r0, r0, #3 */
    q[2] = 0x03A01007u;      /* moveq r1, #7 */
    q[3] = 0x13A01009u;      /* movne r1, #9 */
    q[4] = 0xE3E02000u;      /* mvn r2, #0 */
    q[5] = 0xE2923001u;      /* adds r3, r2, #1  (r3 = 0, C = 1) */
    q[6] = 0xE2A44000u;      /* adc r4, r4, #0: r4 unknown, so r4 stays unknown */
    q[7] = 0xE3A05000u;      /* mov r5, #0 */
    q[8] = 0xE2A55000u;      /* adc r5, r5, #0 = 1 */
    q[9] = 0xE3A06055u;      /* mov r6, #0x55 */
    q[10] = 0xE92D0040u;     /* stmdb sp!, {r6} */
    q[11] = 0xE3A06000u;     /* mov r6, #0 */
    q[12] = 0xE8BD0080u;     /* ldmia sp!, {r7} */
    q[13] = 0xE3540001u;     /* cmp r4, #1 (r4 unknown: flags unknown) */
    q[14] = 0x0AFFFFFEu;     /* beq . : must stop, flags unknown */
    wdEmuInit(&emuG, q, B, 16, NULL);
    wdEmuRun(&emuG, B, 100);
    CHECK(emuG.stop == WD_EMU_UNKCOND && emuG.stopPc == B + 56, "conditional on unknown flags stops (stop %d pc 0x%08X)", emuG.stop, emuG.stopPc);
    CHECK((emuG.known & 2) && emuG.r[1] == 7, "moveq taken, movne skipped (r1 %u)", emuG.r[1]);
    CHECK((emuG.known & 8) && emuG.r[3] == 0 && !(emuG.known & 16), "adds, unknown r4 stays unknown");
    CHECK((emuG.known & 32) && emuG.r[5] == 1, "adc used the carry (r5 %u)", emuG.r[5]);
    CHECK((emuG.known & 128) && emuG.r[7] == 0x55 && emuG.r[13] == WD_EMU_SP, "push and pop through the overlay (r7 0x%X, sp 0x%X)", emuG.r[7], emuG.r[13]);

    /* bl is skipped and clobbers r0-r3, r12, lr; r4 survives. A word before the image stops the run. A store to I/O is dropped. */
    u32 c[8];
    for(int i = 0; i < 8; i++) c[i] = 0xE1A00000u;
    c[0] = 0xE3A04009u;      /* mov r4, #9 */
    c[1] = 0xE3A00001u;      /* mov r0, #1 */
    c[2] = 0xEB000010u;      /* bl somewhere */
    c[3] = 0xE3A01101u;      /* mov r1, #0x40000000 */
    c[4] = 0xE5810000u;      /* str r0, [r1] (r0 unknown, address in the dropped range anyway) */
    c[5] = 0xE12FFF1Eu;      /* bx lr */
    wdEmuInit(&emuG, c, B, 8, NULL);
    wdEmuRun(&emuG, B, 100);
    CHECK(emuG.stop == WD_EMU_BX && emuG.nBl == 1 && !(emuG.known & 1) && (emuG.known & 16) && emuG.r[4] == 9 && emuG.ovN == 0, "bl skipped, bx stops (stop %d bl %u ov %u)", emuG.stop, emuG.nBl, emuG.ovN);
    wdEmuInit(&emuG, c, B, 8, NULL);
    wdEmuRun(&emuG, B + 0x1000, 100);
    CHECK(emuG.stop == WD_EMU_OUTSIDE && emuG.steps == 0, "start outside the image");

    /* shifter: lsl/lsr/asr/ror by immediate and by register, rrx */
    u32 s[12];
    for(int i = 0; i < 12; i++) s[i] = 0xE1A00000u;
    s[0] = 0xE3A00102u;      /* mov r0, #0x80000000 (2 ror 2) */
    s[1] = 0xE1A01FC0u;      /* mov r1, r0, asr #31 = 0xFFFFFFFF */
    s[2] = 0xE1A02FA0u;      /* mov r2, r0, lsr #31 = 1 */
    s[3] = 0xE3A03004u;      /* mov r3, #4 */
    s[4] = 0xE1A04370u;      /* mov r4, r0, ror r3 = 0x08000000 */
    s[5] = 0xE1B05060u;      /* movs r5, r0, rrx: carry-in unknown -> stays unknown, no flags */
    wdEmuInit(&emuG, s, B, 12, NULL);
    wdEmuRun(&emuG, B, 6);
    CHECK(emuG.r[0] == 0x80000000u && emuG.r[1] == 0xFFFFFFFFu && emuG.r[2] == 1 && emuG.r[4] == 0x08000000u, "shifts: 0x%X 0x%X 0x%X 0x%X", emuG.r[0], emuG.r[1], emuG.r[2], emuG.r[4]);
    CHECK(!(emuG.known & 32) && !emuG.psrKnown, "rrx with unknown carry-in stays unknown");
    u32 co;
    bool ck;
    CHECK(wdEmuShift(0x80000001u, 3, 0, true, 1, true, &co, &ck) == 0xC0000000u && co == 1 && ck, "rrx with carry 1");
    CHECK(wdEmuShift(0x80000000u, 1, 0, true, 0, false, &co, &ck) == 0 && co == 1 && ck, "lsr #0 means 32");

    /* bx / mov pc / ldr pc are followed when the target is known */
    #define ENC_LDRPC(rd, idx, lit) (0xE59F0000u | ((u32)(rd) << 12) | (u32)((lit) * 4 - ((idx) * 4 + 8)))
    #define ENC_B(cond, idx, tgt)   (((u32)(cond) << 28) | 0x0A000000u | (u32)(((int)(tgt) - ((int)(idx) + 2)) & 0xFFFFFF))
    u32 a[16];
    for(int i = 0; i < 16; i++) a[i] = 0xE1A00000u;
    a[0] = ENC_LDRPC(0, 0, 3);       /* ldr r0, [lit a3] */
    a[1] = 0xE12FFF10u;              /* bx r0 -> a4 */
    a[2] = 0xE3A06063u;              /* mov r6, #99 (skipped) */
    a[3] = B + 16;
    a[4] = 0xE3A07001u;              /* mov r7, #1 */
    a[5] = ENC_LDRPC(15, 5, 7);      /* ldr pc, [lit a7] -> a8 */
    a[6] = 0xE3A08063u;              /* mov r8, #99 (skipped) */
    a[7] = B + 32;
    a[8] = ENC_LDRPC(1, 8, 11);      /* ldr r1, [lit a11] */
    a[9] = 0xE1A0F001u;              /* mov pc, r1 -> a13 */
    a[10] = 0xE3A09063u;             /* mov r9, #99 (skipped) */
    a[11] = B + 52;
    a[12] = 0xE3A0B063u;             /* mov r11, #99 (skipped) */
    a[13] = 0xE3A0A005u;             /* mov r10, #5 */
    a[14] = 0xEAFFFFFEu;             /* b . */
    wdEmuInit(&emuG, a, B, 16, NULL);
    wdEmuRun(&emuG, B, 40);
    CHECK(emuG.stop == WD_EMU_STEPS && (emuG.known & (1u << 7)) && emuG.r[7] == 1 && (emuG.known & (1u << 10)) && emuG.r[10] == 5, "bx, ldr pc, mov pc followed (stop %d r7 %u r10 %u)", emuG.stop, emuG.r[7], emuG.r[10]);
    CHECK(!(emuG.known & ((1u << 6) | (1u << 8) | (1u << 9) | (1u << 11))), "the words jumped over did not run");
    a[0] = 0xE3A00000u;              /* mov r0, #0 (known, but 0 is not a valid image address) */
    wdEmuInit(&emuG, a, B, 16, NULL);
    wdEmuRun(&emuG, B, 40);
    CHECK(emuG.stop == WD_EMU_OUTSIDE, "bx to a known address outside the image stops (stop %d)", emuG.stop);
    a[0] = 0xE59F0000u | (0u << 12) | 0x10u;    /* a literal that is odd: Thumb target */
    a[0] = ENC_LDRPC(0, 0, 3); a[3] = (B + 16) | 1u;
    wdEmuInit(&emuG, a, B, 16, NULL);
    wdEmuRun(&emuG, B, 40);
    CHECK(emuG.stop == WD_EMU_BX && emuG.stopPc == B + 4, "bx to a Thumb address stops (stop %d)", emuG.stop);

    /* table in the image: ldr r1,[lit]; ldr r2,[r1,#8]; mcr c6,c3 <- the third table word */
    u32 tb[32];
    for(int i = 0; i < 32; i++) tb[i] = 0xE1A00000u;
    tb[0] = ENC_LDRPC(1, 0, 6);      /* ldr r1, [lit] = image address of the table */
    tb[1] = 0xE5912008u;             /* ldr r2, [r1, #8] */
    tb[2] = 0xEE062F13u;             /* mcr p15,0,r2,c6,c3,0 */
    tb[3] = 0xEAFFFFFEu;             /* b . */
    tb[6] = B + 0x40;
    tb[16] = 0x11111111u; tb[17] = 0x22222222u; tb[18] = 0x0810002Du;
    WdMpu mt;
    memset(&mt, 0, sizeof(mt));
    wdEmuInit(&emuG, tb, B, 32, &mt);
    wdEmuRun(&emuG, B, 20);
    CHECK(mt.reg[3] == 0x0810002Du && emuG.nMcrMpu == 1, "table word read from the image: 0x%08X", mt.reg[3]);

    /* both outcomes of a conditional on unknown flags: two paths, two models, conflict reported; a region written before
       the fork is common to both and agrees */
    static WdEmuTree tree;
    u32 f[24];
    for(int i = 0; i < 24; i++) f[i] = 0xE1A00000u;
    f[0] = 0xE3A0002Bu;              /* mov r0, #0x2B */
    f[1] = 0xEE060F11u;              /* mcr c6,c1 <- 0x2B (before the fork) */
    f[2] = 0xE3540001u;              /* cmp r4, #1 (r4 unknown) */
    f[3] = ENC_B(0, 3, 8);           /* beq f8 */
    f[4] = ENC_LDRPC(0, 4, 14);      /* ldr r0, [lit f14] */
    f[5] = 0xEE060F12u;              /* mcr c6,c2 */
    f[6] = ENC_B(14, 6, 10);         /* b f10 */
    f[7] = 0xE1A00000u;
    f[8] = ENC_LDRPC(0, 8, 15);      /* ldr r0, [lit f15] */
    f[9] = 0xEE060F12u;              /* mcr c6,c2 */
    f[10] = 0xEAFFFFFEu;             /* b . */
    f[14] = 0x08000025u;
    f[15] = 0x08000031u;
    wdEmuExplore(&tree, f, B, 24, B, 200);
    CHECK(tree.n == 2 && tree.forks == 1 && tree.forced == 0, "one fork, two paths (n %u forks %u forced %u)", tree.n, tree.forks, tree.forced);
    CHECK(tree.p[0].m.reg[2] == 0x08000025u && tree.p[1].m.reg[2] == 0x08000031u, "each path has its own model: 0x%08X 0x%08X", tree.p[0].m.reg[2], tree.p[1].m.reg[2]);
    CHECK(tree.p[0].m.reg[1] == 0x2Bu && tree.p[1].m.reg[1] == 0x2Bu && (tree.agreeMask & 2) && (tree.conflictMask & 4) && !(tree.agreeMask & 4), "region 1 agrees, region 2 conflicts (agree 0x%X conflict 0x%X)", tree.agreeMask, tree.conflictMask);
    CHECK(tree.best == 0 && tree.p[0].e.nMcrMpu == 2 && tree.p[0].e.stop == WD_EMU_STEPS && tree.p[1].e.stop == WD_EMU_STEPS, "best leaf 0, both end at the step limit");

    /* polling loop on unknown flags: the second visit of the same conditional on a path is forced to "false", so the run ends */
    u32 lp[12];
    for(int i = 0; i < 12; i++) lp[i] = 0xE1A00000u;
    lp[0] = 0xE3550000u;             /* cmp r5, #0 (r5 unknown) */
    lp[1] = ENC_B(1, 1, 0);          /* bne lp0 */
    lp[2] = 0xE3A01007u;             /* mov r1, #7 */
    lp[3] = 0xEAFFFFFEu;             /* b . */
    wdEmuExplore(&tree, lp, B, 12, B, 500);
    CHECK(tree.n == 2 && tree.forks == 1 && tree.forced >= 1, "polling loop: one fork, repeat forced (n %u forks %u forced %u)", tree.n, tree.forks, tree.forced);
    CHECK((tree.p[0].e.known & 2) && tree.p[0].e.r[1] == 7 && (tree.p[1].e.known & 2) && tree.p[1].e.r[1] == 7, "both paths leave the loop and reach the mov");
    CHECK(tree.p[0].e.stopPc == B + 12 && tree.p[1].e.stopPc == B + 12 && tree.p[1].e.nMcr == 0, "both paths end at the b . after the loop (0x%08X 0x%08X)", tree.p[0].e.stopPc, tree.p[1].e.stopPc);

    /* more unknown conditionals than paths: the rest are forced, no overflow of the path array */
    u32 mf[32];
    for(int i = 0; i < 32; i++) mf[i] = 0xE1A00000u;
    for(int i = 0; i < 12; i++) { mf[2 * i] = 0xE3540001u; mf[2 * i + 1] = 0x03A01001u; }   /* cmp r4,#1 ; moveq r1,#1 */
    mf[24] = 0xEAFFFFFEu;
    wdEmuExplore(&tree, mf, B, 32, B, 500);
    CHECK(tree.n == WD_EMU_PATHS && tree.forced > 0, "path array full: %u paths, %u forced", tree.n, tree.forced);

    /* documented MPU table, span lookup, literal scan, 16 bit ticks */
    WdMpu dm;
    memset(&dm, 0, sizeof(dm));
    dm.reg[2] = 0x08000029u; dm.have |= WD_HAVE_REG(2);        /* 0x08000000, 2^21, enabled */
    dm.reg[5] = 0x20000035u; dm.have |= WD_HAVE_REG(5);        /* 2^27: the older size */
    dm.reg[6] = 0x08000021u; dm.have |= WD_HAVE_REG(6);        /* 2^17 */
    dm.reg[7] = 0x08080021u; dm.have |= WD_HAVE_REG(7);        /* base differs from the documented 0x08020000 */
    CHECK(wdMpuDocMatch(&dm, 2) == 1 && wdMpuDocMatch(&dm, 5) == 2 && wdMpuDocMatch(&dm, 6) == 1 && wdMpuDocMatch(&dm, 7) == 3 && wdMpuDocMatch(&dm, 0) == 0, "doc match %u %u %u %u %u", wdMpuDocMatch(&dm, 2), wdMpuDocMatch(&dm, 5), wdMpuDocMatch(&dm, 6), wdMpuDocMatch(&dm, 7), wdMpuDocMatch(&dm, 0));
    CHECK(wdMpuSpanRegion(&dm, 0x08140000u, 0x08170000u) == 2, "slot inside the 2 MB region");
    CHECK(wdMpuSpanRegion(&dm, 0x081F0000u, 0x08210000u) == -1, "range that leaves the region");
    dm.reg[2] = 0x08000027u;                                   /* Luma's 1 MB */
    CHECK(wdMpuSpanRegion(&dm, 0x08140000u, 0x08170000u) == -1 && wdMpuSpanRegion(&dm, 0x080F0000u, 0x08100000u) == 2, "1 MB region: slot above it is unmapped");
    u32 lit[6] = { 0x10003000u, 5, 0x1000300Cu, 0x10003010u, 0x0FFFFFFFu, 0x10003004u }, lo[4];
    CHECK(wdFindWordRange(lit, 6, 0x10003000u, 0x10003010u, lo, 4) == 3 && lo[0] == 0 && lo[1] == 2 && lo[2] == 5, "timer literal scan");
    CHECK(wdTicks16(0xFFF0u, 0x0010u) == 0x20 && wdTicks16(5, 100) == 95, "16 bit tick difference with wrap");
    printf("selftest: A0 code emulator checked (loop with table, flags, conditions, push/pop, bl, bx, shifter, bx/pc follow, image table, fork tree)\n");
}

int main(void)
{
    /* 1. The old branch: the encoder must refuse it, and the old formula must reproduce the crash PC. */
    u32 w = 0;
    int rc = wdEncodeB(SITE, TRAMP, &w);
    printf("selftest: b 0x%08X -> 0x%08X : wdEncodeB rc=%d (distance %d bytes)\n", SITE, TRAMP, rc, (s32)(TRAMP - (SITE + 8)));
    CHECK(rc == -1, "b from the site to ITCM must be out of range, rc=%d", rc);

    s32 relOld = ((s32)(TRAMP - (SITE + 8))) >> 2;      /* the formula of the first build, no range check */
    u32 wOld = 0xEA000000u | ((u32)relOld & 0x00FFFFFFu);
    u32 tOld = 0;
    CHECK(wdDecodeB(SITE, wOld, &tOld), "old word decodes as B");
    printf("selftest: old unchecked word 0x%08X decodes to 0x%08X (crash dump PC 0x09FF8DA0)\n", wOld, tOld);
    CHECK(tOld == 0x09FF8DA0u, "old formula reproduces the crash PC, got 0x%08X", tOld);

    /* 2. Encoder and decoder agree in range, both directions. */
    static const struct { u32 site, target; } br[] = {
        { 0x08007B84, 0x08007700 }, { 0x08007B84, 0x08008000 }, { 0x08000000, 0x09FFFFFC }, { 0x0A000000, 0x08000008 },
    };
    for(unsigned i = 0; i < sizeof(br) / sizeof(br[0]); i++)
    {
        u32 t = 0;
        int r = wdEncodeB(br[i].site, br[i].target, &w);
        CHECK(r == 0 && wdDecodeB(br[i].site, w, &t) && t == br[i].target, "b 0x%08X -> 0x%08X rc=%d w=0x%08X t=0x%08X", br[i].site, br[i].target, r, w, t);
    }
    CHECK(wdEncodeB(0x08000000, 0x0A000008, &w) == -1, "just past +32MB refused");
    CHECK(wdEncodeB(0x0A000000, 0x07FFFFF0, &w) == -1, "just past -32MB refused");

    /* 3. Decode of the original word, and its relocation semantics. */
    WdMemOp m = wdDecodeMemOp(ORIG);
    printf("selftest: word 0x%08X = str r%u, [r%u, #%c%u]%s%s\n", ORIG, m.rd, m.rn, m.up ? '+' : '-', m.imm, m.pre ? "" : " (post)", m.wb ? "!" : "");
    CHECK(m.valid && !m.load && !m.byte && m.pre && m.up && m.wb && m.immForm && m.rd == 5 && m.rn == 0 && m.imm == 4, "decode of 0xE5A05004");
    CHECK(wdEncodeMemOpImm(&m, 0xE) == ORIG, "re-encode of the decode gives back the word");
    u32 after = 0;
    u32 addr = wdMemOpAddr(&m, 0x08000000, &after);
    CHECK(addr == 0x08000004 && after == 0x08000004, "pre-indexed writeback: address 0x%08X, r0 after 0x%08X", addr, after);
    WdMemOp m2 = wdDecodeMemOp(0xE5805004);    /* the form after Luma's rewrite: no writeback */
    addr = wdMemOpAddr(&m2, 0x08000000, &after);
    CHECK(m2.valid && !m2.wb && addr == 0x08000004 && after == 0x08000000, "Luma-normalised form");
    printf("selftest: original writeback form: r0 -> 0x%08X, Luma-normalised: r0 stays 0x%08X (Luma rewrites every kept store this way)\n", 0x08000004u, 0x08000000u);
    WdMemOp m3 = wdDecodeMemOp(0xE4905004);    /* ldr r5, [r0], #4 */
    CHECK(m3.valid && m3.load && !m3.pre && m3.up && m3.imm == 4, "post-indexed load");
    CHECK(wdPcIndependent(ORIG) && wdPcIndependent(0xE5805004), "the store word is PC independent");

    /* 4. PC independence classes. */
    CHECK(wdPcIndependent(0xE24EE004), "sub lr, lr, #4");
    CHECK(wdPcIndependent(0xE92D500F), "stmfd sp!, {r0-r3, r12, lr}");
    CHECK(!wdPcIndependent(0xEB000010), "bl");
    CHECK(!wdPcIndependent(0xE59FF004), "ldr pc, [pc, #4]");
    CHECK(!wdPcIndependent(0xE59F1004), "ldr r1, [pc, #4]");
    CHECK(!wdPcIndependent(0xE28F0010), "add r0, pc, #16");
    CHECK(!wdPcIndependent(0xE12FFF1E), "bx lr");
    CHECK(!wdPcIndependent(0xEE070F15), "mcr");
    CHECK(!wdPcIndependent(0xF57FF04F), "cond 0xF");
    CHECK(!wdPcIndependent(0xE8BD8000), "ldmfd sp!, {pc}");

    /* 5. Whole hook on a synthetic Kernel9 image laid out like the dump: base 0x08006000, site 0x08007B84, handler 0x08007700. */
    enum { WORDS = 0x2000 / 4 };
    u32 img[WORDS];
    for(unsigned i = 0; i < WORDS; i++) img[i] = 0xE1A00000;           /* nop filler */
    u32 siteIdx = (SITE - K9BASE) / 4, hIdx = (HANDLER - K9BASE) / 4;
    img[hIdx] = 0xE24EE004;                                             /* sub lr, lr, #4 */
    img[hIdx + 1] = 0xE92D500F;                                         /* stmfd sp!, {r0-r3, r12, lr} */
    u32 litIdx = siteIdx + 20, litAddr = K9BASE + 4 * litIdx, ldrIdx = siteIdx - 6, ldrAt = K9BASE + 4 * ldrIdx;
    img[litIdx] = HANDLER;
    img[ldrIdx] = 0xE59F5000 | (litAddr - (ldrAt + 8));                 /* ldr r5, [pc, #imm] */
    img[siteIdx] = 0xE5805004;                                          /* after Luma's rewrite */
    u32 found = wdFindHandler(img, K9BASE, sizeof(img), siteIdx, 5);
    printf("selftest: handler found by backward scan: 0x%08X\n", found);
    CHECK(found == HANDLER, "wdFindHandler (ldr literal) got 0x%08X", found);
    CHECK(wdFindHandler(img, K9BASE, sizeof(img), siteIdx, 4) == 0, "no loader for r4");

    u32 img2[WORDS]; memcpy(img2, img, sizeof(img));
    img2[ldrIdx] = 0xE24F5E48;                                           /* sub r5, pc, #(0x48 ror 28 = 0x480) */
    u32 want = ldrAt + 8 - 0x480;
    u32 found2 = wdFindHandler(img2, K9BASE, sizeof(img2), siteIdx, 5);
    CHECK(found2 == want, "sub rD, pc form: 0x%08X vs 0x%08X", found2, want);

    u32 pristine[WORDS]; memcpy(pristine, img, sizeof(img));    /* the install below modifies img */
    u32 tr[8];
    WdHookInfo info;
    rc = wdInstallAtHandler(img, K9BASE, sizeof(img), found, tr, TRAMP, STUB, &info);
    CHECK(rc == 0, "install rc=%d", rc);
    printf("selftest: handler 0x%08X: displaced 0x%08X 0x%08X; entry words 0x%08X 0x%08X; entry jump target 0x%08X\n",
           info.handler, info.disp0, info.disp1, info.entry0, info.entry1, info.entryTarget);
    printf("selftest: trampoline 0x%08X: %08X %08X %08X %08X %08X %08X; return jump target 0x%08X\n",
           TRAMP, tr[0], tr[1], tr[2], tr[3], tr[4], tr[5], info.returnTarget);
    CHECK(info.entryTarget == STUB && img[hIdx] == WD_LDR_PC_PCM4 && img[hIdx + 1] == STUB, "entry jumps to the stub");
    CHECK(tr[0] == 0xE24EE004 && tr[1] == 0xE92D500F && tr[2] == WD_LDR_PC_PCM4 && tr[3] == HANDLER + 8 && tr[5] == TRAMP, "trampoline words");
    CHECK(info.returnTarget == HANDLER + 8, "return jump goes to handler + 8");

    /* Simulated execution: IRQ vector -> handler entry -> stub; stub forwards to t[5] -> displaced words -> return. */
    u32 lit = 0;
    CHECK(wdDecodeLdrPcLiteralAddr(HANDLER, img[hIdx], &lit) && img[(lit - K9BASE) / 4] == STUB, "sim: entry reaches the stub");
    CHECK(tr[5] == TRAMP, "sim: stub forwards to the trampoline start");
    CHECK(wdDecodeLdrPcLiteralAddr(TRAMP + 8, tr[2], &lit) && lit == TRAMP + 12 && tr[3] == HANDLER + 8, "sim: trampoline returns to handler + 8");

    /* Negative cases: nothing may be written. */
    u32 img3[WORDS]; memcpy(img3, img, sizeof(img)); memset(tr, 0, sizeof(tr));
    img3[hIdx] = 0xEB000010;                                            /* bl: not relocatable */
    u32 copy[WORDS]; memcpy(copy, img3, sizeof(img3));
    CHECK(wdInstallAtHandler(img3, K9BASE, sizeof(img3), HANDLER, tr, TRAMP, STUB, 0) == -2 && memcmp(copy, img3, sizeof(img3)) == 0 && tr[0] == 0, "bl at handler refused, nothing written");
    CHECK(wdInstallAtHandler(img3, K9BASE, sizeof(img3), K9BASE - 8, tr, TRAMP, STUB, 0) == -1, "handler outside image refused");

    /* 6. Review fixes. */
    /* 6a. wdFindHandler must not skip an instruction that changes rD after the literal load. */
    u32 img4[WORDS]; memcpy(img4, pristine, sizeof(img));
    img4[ldrIdx + 1] = 0xE2855001;                                       /* add r5, r5, #1 */
    CHECK(wdFindHandler(img4, K9BASE, sizeof(img4), siteIdx, 5) == 0, "add r5,r5,#1 after the ldr: refused");
    img4[ldrIdx + 1] = 0xE5805008;                                       /* str r5, [r0, #8]: no write of r5, skipped */
    CHECK(wdFindHandler(img4, K9BASE, sizeof(img4), siteIdx, 5) == HANDLER, "a store of r5 does not hide the loader");
    img4[ldrIdx + 1] = 0xE3550000;                                       /* cmp r5, #0: ditto */
    CHECK(wdFindHandler(img4, K9BASE, sizeof(img4), siteIdx, 5) == HANDLER, "a compare of r5 does not hide the loader");
    img4[ldrIdx + 1] = 0xE1A05000;                                       /* mov r5, r0 */
    CHECK(wdFindHandler(img4, K9BASE, sizeof(img4), siteIdx, 5) == 0, "mov r5,r0 after the ldr: refused");
    img4[ldrIdx + 1] = 0xE5905000;                                       /* ldr r5, [r0] */
    CHECK(wdFindHandler(img4, K9BASE, sizeof(img4), siteIdx, 5) == 0, "ldr r5,[r0] after the ldr: refused");

    /* 6b. A jump to handler + 4 (or a pointer to it) refuses the hook; a jump to the handler itself is fine. */
    u32 img5[WORDS], tr5[8], plan[8]; memcpy(img5, pristine, sizeof(img));
    u32 bAt = K9BASE + 0x100, bw = 0;
    wdEncodeB(bAt, HANDLER, &bw); img5[0x100 / 4] = bw;
    CHECK(wdPlanHook(img5, K9BASE, sizeof(img5), HANDLER, plan, TRAMP, STUB, 0) == 0, "B to the handler entry is fine");
    wdEncodeB(bAt, HANDLER + 4, &bw); img5[0x100 / 4] = bw;
    CHECK(wdPlanHook(img5, K9BASE, sizeof(img5), HANDLER, plan, TRAMP, STUB, 0) == -4, "B to handler+4 refused");
    img5[0x100 / 4] = 0xE1A00000; img5[0x200 / 4] = HANDLER + 4;
    CHECK(wdPlanHook(img5, K9BASE, sizeof(img5), HANDLER, plan, TRAMP, STUB, 0) == -4, "literal handler+4 refused");
    memset(tr5, 0, sizeof(tr5)); memcpy(copy, img5, sizeof(img5));
    CHECK(wdInstallAtHandler(img5, K9BASE, sizeof(img5), HANDLER, tr5, TRAMP, STUB, 0) == -4 && memcmp(copy, img5, sizeof(img5)) == 0 && tr5[0] == 0, "-4: nothing written");

    /* 6c. The dry run (wdPlanHook) never writes the image, and plans exactly what the install writes. */
    u32 img6[WORDS]; memcpy(img6, pristine, sizeof(img6)); memcpy(copy, img6, sizeof(img6));
    WdHookInfo pinfo;
    CHECK(wdPlanHook(img6, K9BASE, sizeof(img6), HANDLER, plan, TRAMP, STUB, &pinfo) == 0 && memcmp(copy, img6, sizeof(img6)) == 0, "plan leaves the image unchanged");
    u32 tr6[8]; WdHookInfo iinfo;
    CHECK(wdInstallAtHandler(img6, K9BASE, sizeof(img6), HANDLER, tr6, TRAMP, STUB, &iinfo) == 0 && memcmp(plan, tr6, sizeof(tr6)) == 0, "planned trampoline equals installed trampoline");
    CHECK(pinfo.entry0 == iinfo.entry0 && pinfo.entry1 == iinfo.entry1 && pinfo.entryTarget == iinfo.entryTarget && pinfo.returnTarget == iinfo.returnTarget, "planned info equals installed info");
    printf("selftest: dry-run plan: entry 0x%08X 0x%08X, trampoline %08X %08X %08X %08X, return 0x%08X\n",
           pinfo.entry0, pinfo.entry1, plan[0], plan[1], plan[2], plan[3], pinfo.returnTarget);

    /* 6d. Flag file mode: only "arm" arms. */
    static const struct { const char *s; int want; } fm[] = {
        { "", 0 }, { "dry", 0 }, { "dry\n", 0 }, { "DRY", 0 }, { "arm", 1 }, { "arm\n", 1 }, { "ARM\r\n", 1 }, { "  Arm  ", 1 },
        { "arm dry", 0 }, { "dry arm", 0 }, { "armed", 0 }, { "arms", 0 }, { "ar", 0 }, { "x", 0 }, { "1", 0 }, { "yes", 0 },
        { "# dry\narm", 0 }, { "\n\narm\n", 1 },
    };
    for(unsigned i = 0; i < sizeof(fm) / sizeof(fm[0]); i++)
        CHECK(wdParseMode(fm[i].s, (u32)strlen(fm[i].s)) == fm[i].want, "flag \"%s\" -> %d, want %d", fm[i].s, wdParseMode(fm[i].s, (u32)strlen(fm[i].s)), fm[i].want);
    CHECK(wdParseMode("arm", 0) == 0, "length 0 is dry");
    printf("selftest: flag modes checked (empty/dry/unknown = dry run, only 'arm' arms)\n");

    /* 7. Stage A0 survey helpers (wdprobe_a0.h). */
    {
        WdMcr c;
        CHECK(wdDecodeMcrP15(0xEE060F10u | (3u << 12) | 2u, &c) && c.opc1 == 0 && c.crn == 6 && c.rt == 3 && c.crm == 2 && c.opc2 == 0, "mcr p15,0,r3,c6,c2,0");
        CHECK(wdDecodeMcrP15(0xEE050F32u, &c) && c.crn == 5 && c.crm == 2 && c.opc2 == 1 && c.rt == 0, "mcr p15,0,r0,c5,c2,1 fields");
        CHECK(wdDecodeMcrP15(0xEE070F90u, &c) && c.crn == 7 && c.crm == 0 && c.opc2 == 4, "wfi is mcr p15,0,r0,c7,c0,4");
        CHECK(!wdDecodeMcrP15(0xEE160F10u, &c), "mrc is not mcr");
        CHECK(!wdDecodeMcrP15(0xEE060E10u, &c), "p14 is not p15");
        CHECK(!wdDecodeMcrP15(0x1E060F10u, &c), "conditional mcr ignored");

        /* resolver: mov, mov+orr, ldr literal, mvn, sub, refusals */
        enum { N = 32 };
        u32 im[N];
        for(int i = 0; i < N; i++) im[i] = 0xE1A00000u;   /* nop */
        u32 val = 0;
        im[0] = 0xE3A0003Fu;                  /* mov r0, #0x3f */
        im[1] = 0xE3800C01u;                  /* orr r0, r0, #0x100 */
        im[2] = 0xEE060F10u;                  /* mcr c6,c0 using r0 */
        CHECK(wdResolveReg(im, 0x08000000u, N, 2, 0, 8, &val) == 1 && val == 0x13Fu, "mov+orr -> 0x%X", val);
        im[3] = 0xE59F1010u;                  /* ldr r1, [pc, #16]: pc = base+12+8, literal at base+36 */
        im[9] = 0x20000035u;
        CHECK(wdResolveReg(im, 0x08000000u, N, 4, 1, 8, &val) == 1 && val == 0x20000035u, "ldr literal -> 0x%X", val);
        im[3] = 0xE3E01000u;                  /* mvn r1, #0 */
        CHECK(wdResolveReg(im, 0x08000000u, N, 4, 1, 8, &val) == 1 && val == 0xFFFFFFFFu, "mvn");
        im[3] = 0xE3A01A0Fu;                  /* mov r1, #0xF000 */
        im[4] = 0xE2411001u;                  /* sub r1, r1, #1 */
        CHECK(wdResolveReg(im, 0x08000000u, N, 5, 1, 8, &val) == 1 && val == 0xEFFFu, "mov+sub -> 0x%X", val);
        im[4] = 0xEB000000u;                  /* bl: stops the walk */
        CHECK(wdResolveReg(im, 0x08000000u, N, 5, 1, 8, &val) == 0, "branch stops the walk");
        im[4] = 0x13A01001u;                  /* movne r1, #1: conditional write */
        CHECK(wdResolveReg(im, 0x08000000u, N, 5, 1, 8, &val) == 0, "conditional write unresolved");
        im[3] = 0xE5921000u;                  /* ldr r1, [r2] */
        im[4] = 0xE1A00000u;
        CHECK(wdResolveReg(im, 0x08000000u, N, 5, 1, 8, &val) == 0, "ldr from register unresolved");
        im[3] = 0xE3A01001u;
        im[4] = 0xE3A01002u;
        CHECK(wdResolveReg(im, 0x08000000u, N, 5, 1, 8, &val) == 1 && val == 2, "latest write wins");
        im[4] = 0xE1A00000u;                  /* nop: the mov r1 at index 3 is two words back */
        CHECK(wdResolveReg(im, 0x08000000u, N, 5, 1, 2, &val) == 1 && val == 1, "within the back limit");
        CHECK(wdResolveReg(im, 0x08000000u, N, 5, 1, 1, &val) == 0, "beyond the back limit");
        CHECK(wdResolveReg(im, 0x08000000u, N, 5, 15, 8, &val) == 0, "r15 refused");
        im[3] = 0xE59F1FF4u;                  /* ldr r1, [pc, #0xFF4]: literal outside the image */
        im[4] = 0xE1A00000u;
        CHECK(wdResolveReg(im, 0x08000000u, N, 5, 1, 8, &val) == 0, "literal outside the image refused");

        /* MPU model: region 0 everything, region 1 ARM9 RAM 2 MB, region 2 FCRAM 256 MB */
        WdMpu m;
        memset(&m, 0, sizeof(m));
        WdMcr c6_0 = {0, 6, 0, 0, 0}, c6_1 = {0, 6, 0, 0, 1}, c6_2 = {0, 6, 0, 0, 2}, c2d = {0, 2, 0, 0, 0}, c2i = {0, 2, 0, 1, 0},
              c3d = {0, 3, 0, 0, 0}, c5d = {0, 5, 0, 2, 0}, c5i = {0, 5, 0, 3, 0}, bad = {1, 6, 0, 0, 0}, c6_9 = {0, 6, 0, 0, 9}, c7 = {0, 7, 0, 4, 0};
        CHECK(wdMpuAbsorb(&m, &c6_0, 0x0000003Fu), "c6 region 0");   /* base 0, field 31 = 2^32, enabled */
        CHECK(wdMpuAbsorb(&m, &c6_1, 0x08000029u), "c6 region 1");   /* 0x08000000, field 20 = 2^21, enabled */
        CHECK(wdMpuAbsorb(&m, &c6_2, 0x20000037u), "c6 region 2");   /* 0x20000000, field 27 = 2^28, enabled */
        CHECK(wdMpuAbsorb(&m, &c2d, 0x06), "c2 data");
        CHECK(wdMpuAbsorb(&m, &c2i, 0x02), "c2 instr");
        CHECK(wdMpuAbsorb(&m, &c3d, 0x04), "c3 data");
        CHECK(wdMpuAbsorb(&m, &c5d, 0x00000330u), "c5 ext data AP");
        CHECK(wdMpuAbsorb(&m, &c5i, 0x00000600u), "c5 ext instr AP");
        CHECK(!wdMpuAbsorb(&m, &bad, 1) && !wdMpuAbsorb(&m, &c6_9, 1) && !wdMpuAbsorb(&m, &c7, 1), "non-MPU MCRs ignored");
        u32 b, lg, en;
        wdMpuRegion(0x08000029u, &b, &lg, &en);
        CHECK(b == 0x08000000u && lg == 21 && en == 1, "region decode 0x08000029 -> base 0x%X lg %u en %u", b, lg, en);
        wdMpuRegion(0x20000036u, &b, &lg, &en);
        CHECK(b == 0x20000000u && lg == 28 && en == 0, "disabled region decode");
        CHECK(wdMpuLookup(&m, 0x20000000u) == 2, "FCRAM -> region 2, got %d", wdMpuLookup(&m, 0x20000000u));
        CHECK(wdMpuLookup(&m, 0x2FFFFFFFu) == 2, "last byte of region 2");
        CHECK(wdMpuLookup(&m, 0x30000000u) == 0, "above region 2 falls to region 0");
        CHECK(wdMpuLookup(&m, 0x08100000u) == 1 && wdMpuLookup(&m, 0x08200000u) == 0, "ARM9 RAM region 1 covers 2 MB");
        CHECK(((m.dCache >> 2) & 1) == 1 && ((m.dBuf >> 2) & 1) == 1 && ((m.apD >> 8) & 15) == 3 && ((m.apI >> 8) & 15) == 6, "model fields");
        CHECK(wdMpuLookup(&m, 0xFFFF0000u) == 0, "region 0 (4 GB) covers the top");
        WdMpu empty;
        memset(&empty, 0, sizeof(empty));
        CHECK(wdMpuLookup(&empty, 0x20000000u) == -1, "empty model has no region");
        CHECK(!wdMpuRegionHas(0x20000036u, 0x20000000u), "disabled region matches nothing");
        CHECK(strcmp(wdApName(3), "RW") == 0 && strcmp(wdApName(0), "none") == 0 && strcmp(wdApName(6), "RO") == 0 && strcmp(wdApName(4), "reserved") == 0, "AP names");

        /* WFI scan and loop detection */
        u32 k9[64];
        for(int i = 0; i < 64; i++) k9[i] = 0xE1A00000u;
        k9[10] = 0xEE070F90u;                 /* wfi r0 */
        k9[11] = 0xEAFFFFFDu;                 /* b: target = 11 + 2 - 3 = index 10 */
        k9[30] = 0xEE070F90u | (4u << 12);    /* wfi r4, no loop */
        k9[40] = 0xEE070F9Fu;                 /* not a WFI (CRm 15) */
        u32 hit[4];
        CHECK(wdFindMasked(k9, 64, 0xFFFF0FFFu, 0xEE070F90u, hit, 4) == 2 && hit[0] == 10 && hit[1] == 30, "two WFI hits");
        CHECK(wdFindMasked(k9, 64, 0xFFFF0FFFu, 0xEE070F90u, hit, 1) == 2 && hit[0] == 10, "total counted past max");
        CHECK(wdDecodeB(0x08000000u + 4 * 11, k9[11], &lg) && lg == 0x08000000u + 4 * 10, "test branch targets index 10");
        CHECK(wdLoopAround(k9, 0x08000000u, 64, 10, 8) == 11, "loop around the WFI at 10");
        CHECK(wdLoopAround(k9, 0x08000000u, 64, 30, 8) == 0, "no loop at 30");
        k9[31] = 0xEA000010u;                 /* forward branch only */
        CHECK(wdLoopAround(k9, 0x08000000u, 64, 30, 8) == 0, "forward branch is not a loop");
        k9[31] = 0xEAFFFFF0u;                 /* backward, far before the window */
        CHECK(wdLoopAround(k9, 0x08000000u, 64, 30, 8) == 0, "far backward branch is not a loop");
        k9[31] = 0xEAFFFFFAu;                 /* target = 31 + 2 - 6 = index 27: inside idx-8..idx */
        CHECK(wdLoopAround(k9, 0x08000000u, 64, 30, 8) == 28, "backward branch into the window");

        /* free ranges */
        WdRange used[5] = { {0x08000000u, 0x08006000u}, {0x08006000u, 0x08100000u}, {0x08028000u, 0x08040000u}, {0x08110000u, 0x08120000u}, {0x08170000u, 0x08190000u} }, fr[8];
        u32 nf = wdFreeRanges(used, 5, 0x08000000u, 0x08180000u, fr, 8);
        CHECK(nf == 2 && fr[0].lo == 0x08100000u && fr[0].hi == 0x08110000u && fr[1].lo == 0x08120000u && fr[1].hi == 0x08170000u, "free gaps (n=%u)", nf);
        CHECK(wdFreeRanges(used, 0, 0x08000000u, 0x08001000u, fr, 8) == 1 && fr[0].lo == 0x08000000u && fr[0].hi == 0x08001000u, "no used ranges: whole window");
        WdRange all[1] = { {0x07000000u, 0x09000000u} };
        CHECK(wdFreeRanges(all, 1, 0x08000000u, 0x08180000u, fr, 8) == 0, "fully used: nothing free");
        CHECK(wdFreeRanges(used, 5, 0x08000000u, 0x08180000u, fr, 1) == 1, "maxOut respected");
        WdRange empt[2] = { {0x08010000u, 0x08010000u}, {0x08020000u, 0x08010000u} };
        CHECK(wdFreeRanges(empt, 2, 0x08000000u, 0x08100000u, fr, 8) == 1 && fr[0].hi == 0x08100000u, "empty and inverted ranges ignored");

        /* timer arithmetic: 8000 iterations * 68 cycles at 134.056 MHz = 544000 cycles in 272003 ticks of 67.028 MHz */
        CHECK(wdCpuMhzX100(544000u, 272003u) >= 13380 && wdCpuMhzX100(544000u, 272003u) <= 13430, "134 MHz case: %u", wdCpuMhzX100(544000u, 272003u));
        CHECK(wdCpuMhzX100(544000u, 544006u) >= 6690 && wdCpuMhzX100(544000u, 544006u) <= 6715, "67 MHz case: %u", wdCpuMhzX100(544000u, 544006u));
        CHECK(wdCpuMhzX100(1, 0) == 0 && wdCpuMhzX100(700000u, 100) == 0, "range guards");
        CHECK(wdLoopsPerMs(8000, 272003u) >= 1970 && wdLoopsPerMs(8000, 272003u) <= 1975, "loops per ms: %u", wdLoopsPerMs(8000, 272003u));
        CHECK(wdLoopsPerMs(70000, 1000) == 0 && wdLoopsPerMs(1, 0) == 0, "loops/ms guards");
        /* tight idle loop: WFI then an unconditional B to the WFI or up to 2 words before it (the real Kernel9 idle thread) */
        CHECK(wdTightIdle(k9, 0x08000000u, 64, 10), "wfi; b wfi (0xEAFFFFFD) is tight");
        k9[31] = 0xEAFFFFFCu;                 /* target = 31 + 2 - 4 = 29 = idx - 1 */
        CHECK(wdTightIdle(k9, 0x08000000u, 64, 30), "target one word before the WFI is tight");
        k9[31] = 0xEAFFFFFBu;                 /* idx - 2 */
        CHECK(wdTightIdle(k9, 0x08000000u, 64, 30), "target two words before the WFI is tight");
        k9[31] = 0xEAFFFFFAu;                 /* idx - 3 */
        CHECK(!wdTightIdle(k9, 0x08000000u, 64, 30), "target three words before is not tight");
        k9[31] = 0x1AFFFFFDu;                 /* conditional */
        CHECK(!wdTightIdle(k9, 0x08000000u, 64, 30), "conditional B is not tight");
        k9[31] = 0xEB000000u;                 /* bl */
        CHECK(!wdTightIdle(k9, 0x08000000u, 64, 30), "bl is not tight");
        k9[31] = 0xEA000010u;                 /* forward */
        CHECK(!wdTightIdle(k9, 0x08000000u, 64, 30), "forward B is not tight");
        CHECK(!wdTightIdle(k9, 0x08000000u, 64, 63), "WFI at the last word: no word after it");
        printf("selftest: A0 helpers checked (MCR decode, register resolver, MPU model, WFI scan, tight idle, free ranges, timer maths)\n");
        testEmu();
    }

    printf("selftest: %s (%d failure%s)\n", fails ? "FAILED" : "PASS", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
