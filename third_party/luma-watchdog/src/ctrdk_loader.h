/* ctrdk-loader (GPLv3). Part of the modified Luma3DS build in third_party/luma-watchdog: MODIFIED VERSION, NOT the
   original Luma3DS; do not report problems with it to the Luma3DS authors. See LICENSE-GPLv3. */

#pragma once

#include "types.h"
#include "3dsheaders.h"
#include "wdprobe_a0.h"

/* Patch time module loader (design: docs/archive/ARM9_COPROCESSOR_DESIGN.md section 7a; README.md of this directory).
   Flag files sdmc:/luma/ctrdk/<name> = off / dry / on (missing = off), modules sdmc:/luma/ctrdk/modules/<name>.ctrdkmod.
   Log: sdmc:/luma/ctrdk/loader.log. Nothing here can fail the boot: every error ends in "module not loaded". */

#define CTRDK_STAGE_RAW  0x22000000u    /* FCRAM staging of the module files (0x40000 per file) */
#define CTRDK_STAGE_IMG  0x23000000u    /* FCRAM staging of the section that becomes FIRM section 3 */

/* 1. Before the IRQ hook site is located (SD mounted): read flags and module files, parse, check, log. */
void ctrdkLoaderScan(void);
bool ctrdkLoaderWantsHook(void);   /* a parsed module has flag dry or on: analyse the hook sites (dry logs them) */
bool ctrdkLoaderWantsArm(void);    /* a module is accepted for "on" (only possible in an A0_VERIFIED build) */

/* 2. After the Kernel9 IRQ hook decision. irqHookInstalled = the IRQ hook was really written. Applies the module patches
   and the idle hook, fills the ITCM table, builds FIRM section 3, writes the log. Always returns 0. */
u32 patchCtrdkLoader(Firm *firm, u8 *arm9Section, u32 section2Size, u32 kernel9Size, u32 kernel9Address, bool irqHookInstalled);

/* ITCM symbols (ctrdk_disp.c, ctrdk_asm.s) */
extern void ctrdkIdleStub(void);
extern u32 ctrdkIdleTramp[8];
extern u32 ctrdkMcuReboot(void);
extern void ctrdkFlushAll(void);

/* from wdprobe.c: the A0 "candidate free" ARM9 RAM ranges computed from this firmware (the same code as the survey) */
u32 wdA0Free(const Firm *fw, u8 *arm9Section, u32 section2Size, u32 kernel9Size, u32 kernel9Address, WdRange *fr, u32 maxFr, bool log);
