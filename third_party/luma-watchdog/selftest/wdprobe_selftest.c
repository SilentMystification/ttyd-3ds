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

static int fails;
#define CHECK(c, ...) do { if(!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while(0)

#define SITE   0x08007B84u
#define TRAMP  0x01FF8DA0u
#define ORIG   0xE5A05004u
#define K9BASE 0x08006000u
#define HANDLER 0x08007700u
#define STUB   0x01FF8E40u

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

    printf("selftest: %s (%d failure%s)\n", fails ? "FAILED" : "PASS", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
