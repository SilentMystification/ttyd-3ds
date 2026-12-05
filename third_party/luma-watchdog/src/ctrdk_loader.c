/* ctrdk-loader (GPLv3). Part of the modified Luma3DS build in third_party/luma-watchdog: MODIFIED VERSION, NOT the
   original Luma3DS; do not report problems with it to the Luma3DS authors. See LICENSE-GPLv3.

   Patch time part of the module loader. Runs inside Luma's NATIVE_FIRM patching (firm.c), with the SD card mounted.
   The decisions are in the pure headers (ctrdk_mod.h, ctrdk_idle.h) that the host self-test checks; this file only
   does the file and memory work around them. */

#define CTRDK_USE_CFG_H 1       /* A0_VERIFIED and the slot overrides come from build.sh's ctrdk_cfg.h */
#include "ctrdk_loader.h"
#include "fs.h"
#include "memory.h"
#include "fmt.h"
#include "fatfs/ff.h"
#include "wdprobe_arm.h"
#include "ctrdk_api.h"
#include "ctrdk_mod.h"
#include "ctrdk_idle.h"

#define CK_DIR     "sdmc:/luma/ctrdk"
#define CK_MODDIR  CK_DIR "/modules"
#define CK_LOGPATH CK_DIR "/loader.log"
#define CK_RAWMAX  0x40000u
#define CK_MAXFILES 8u

extern CtrdkItcmTab ctrdkTab;

typedef struct {
    char name[28];
    u32 mode;                   /* CTRDK_MODE_* after demotion */
    u32 rawAddr, rawSize;
    int err;                    /* CTRDK_E_* of the parse and slot check; 0 = accepted */
    CtrdkModInfo info;
    bool take;                  /* final: in the ITCM table and the staged section */
} CkMod;

static CkMod mods[CTRDK_MAX_MODS];
static u32 nMods, nFiles;
static CtrdkAlloc alloc;
static char ckLog[8192];
static u32 ckLen;
static bool ckAny;

#define CKLOG(...) do { if(ckLen < sizeof(ckLog) - 300) ckLen += sprintf(ckLog + ckLen, __VA_ARGS__); } while(0)

static const char *modeName(u32 m) { return m == CTRDK_MODE_ON ? "on" : m == CTRDK_MODE_DRY ? "dry" : "off"; }

void ctrdkLoaderScan(void)
{
    nMods = 0;
    nFiles = 0;
    ckLen = 0;
    ckAny = false;
    alloc.n = 0;

    DIR dir;
    if(f_opendir(&dir, CK_MODDIR) != FR_OK) return;     /* no module directory: nothing to do, no log */

    CKLOG("ctrdk-loader %lu.%lu, build %s, slot table %s\n", (u32)(CTRDK_LOADER_VERSION >> 16), (u32)(CTRDK_LOADER_VERSION & 0xFFFF),
          CTRDK_A0_VERIFIED ? "A0_VERIFIED (on mode possible)" : "UNVERIFIED (on mode refused, dry only)", ctrdkSlotsValid() ? "ok" : "INVALID");
    ckAny = true;

    FILINFO fi;
    while(f_readdir(&dir, &fi) == FR_OK && fi.fname[0] != 0)
    {
        char nm[28], path[300];
        if(fi.fname[0] == '.' || !ctrdkModFlagName(fi.fname, nm, sizeof(nm))) continue;
        if(++nFiles > CK_MAXFILES) { CKLOG("more than %lu module files, the rest is ignored\n", (u32)CK_MAXFILES); break; }

        //Flag file: missing = off
        FILINFO st;
        sprintf(path, CK_DIR "/%s", nm);
        if(f_stat(path, &st) != FR_OK) { CKLOG("%s: no flag file %s: off\n", nm, path); continue; }
        char flag[33];
        u32 flen = fileRead(flag, path, sizeof(flag) - 1);
        u32 mode = ctrdkParseFlag(flag, flen);
        if(mode == CTRDK_MODE_OFF) { CKLOG("%s: flag off\n", nm); continue; }
        if(nMods >= CTRDK_MAX_MODS) { CKLOG("%s: more than %lu modules, ignored\n", nm, (u32)CTRDK_MAX_MODS); continue; }
        u32 eff = ctrdkEffectiveMode(mode, CTRDK_A0_VERIFIED);
        if(eff != mode)
        {
            CKLOG("%s: flag on REFUSED: this build is not A0_VERIFIED (slot ranges and idle hook unverified); treated as dry\n", nm);
            mode = eff;
        }

        CkMod *m = &mods[nMods];
        memset(m, 0, sizeof(*m));
        memcpy(m->name, nm, sizeof(m->name));
        m->name[sizeof(m->name) - 1] = 0;
        m->mode = mode;
        sprintf(path, CK_MODDIR "/%s", fi.fname);
        u32 size = getFileSize(path);
        m->rawAddr = CTRDK_STAGE_RAW + nMods * CK_RAWMAX;
        if(size == 0 || size > CK_RAWMAX) { CKLOG("%s: file %s unreadable or empty or larger than %lu bytes: not loaded\n", nm, path, (u32)CK_RAWMAX); continue; }
        m->rawSize = fileRead((void *)m->rawAddr, path, CK_RAWMAX);
        if(m->rawSize != size) { CKLOG("%s: read error: not loaded\n", nm); continue; }

        int e = ctrdkModParse((const u8 *)m->rawAddr, m->rawSize, &m->info);
        if(e == CTRDK_E_OK) e = ctrdkAllocGrant(&alloc, &m->info, 0, 0, 0);
        m->err = e;
        if(e != CTRDK_E_OK) { CKLOG("%s: REFUSED: %s (file %lu bytes)\n", nm, ctrdkErrName(e), m->rawSize); continue; }

        CKLOG("%s: mode %s, id %lu v0x%lX, %lu bytes code, RAM 0x%08lX+0x%lX, entries init +0x%lX tick %s idle %s, budgets tick %lu us idle %lu us, %lu patches, CRC ok\n",
              nm, modeName(mode), m->info.h.module_id, m->info.h.module_version, m->info.h.code_size, m->info.h.load_addr, m->info.h.ram_bytes,
              m->info.h.entry_init, m->info.h.entry_tick == CTRDK_MOD_NONE ? "none" : "yes", m->info.h.entry_idle == CTRDK_MOD_NONE ? "none" : "yes",
              m->info.tickBudgetUs, m->info.idleBudgetUs, m->info.h.patch_count);
        nMods++;
    }
    f_closedir(&dir);
}

bool ctrdkLoaderWantsHook(void)
{
    for(u32 i = 0; i < nMods; i++) if(mods[i].err == 0 && mods[i].mode != CTRDK_MODE_OFF) return true;
    return false;
}

bool ctrdkLoaderWantsArm(void)
{
    for(u32 i = 0; i < nMods; i++) if(mods[i].err == 0 && mods[i].mode == CTRDK_MODE_ON) return true;
    return false;
}

#define CK_CP15_READ(var, crn, crm, op2) __asm__ volatile("mrc p15, 0, %0, " #crn ", " #crm ", " #op2 : "=r"(var))

/* Luma's own MPU, now (payload time). The FIRM sections, the staged section 3 too, are copied by Luma's chainloader (chainloader.c xmemcpy loop)
   under THIS MPU and before Kernel9 runs; region 3 maps only 0x08000000-0x080FFFFF. A load address above it data-aborts (A0 boot 2 log:
   "ARM9 RAM 1 MB+ 0x08100000 -> no region"); the N3DS extra RAM is also still hidden then (3dbrew: Kernel9 crt0 writes CFG9_EXTMEMCNT9). */
static void ckPayloadMpu(WdMpu *m)
{
    u32 v;
    memset(m, 0, sizeof(*m));
    CK_CP15_READ(v, c6, c0, 0); m->reg[0] = v;
    CK_CP15_READ(v, c6, c1, 0); m->reg[1] = v;
    CK_CP15_READ(v, c6, c2, 0); m->reg[2] = v;
    CK_CP15_READ(v, c6, c3, 0); m->reg[3] = v;
    CK_CP15_READ(v, c6, c4, 0); m->reg[4] = v;
    CK_CP15_READ(v, c6, c5, 0); m->reg[5] = v;
    CK_CP15_READ(v, c6, c6, 0); m->reg[6] = v;
    CK_CP15_READ(v, c6, c7, 0); m->reg[7] = v;
    m->have = 0xFFu;
}

static u32 ticksOfUs(u32 us) { u32 t = (us * 1072u) >> 10; return t > 0xFFFFu ? 0xFFFFu : t; }

u32 patchCtrdkLoader(Firm *firm, u8 *arm9Section, u32 section2Size, u32 kernel9Size, u32 kernel9Address, bool irqHookInstalled)
{
    if(!ckAny) return 0;

    bool wantOn = ctrdkLoaderWantsArm();
    WdRange fr[9];
    u32 nfr = 0;

    CKLOG("Kernel9 image 0x%08lX, %lu bytes; IRQ hook %s\n", kernel9Address, kernel9Size, irqHookInstalled ? "INSTALLED" : "not installed");

    if(wantOn)
    {
        nfr = wdA0Free(firm, arm9Section, section2Size, kernel9Size, kernel9Address, fr, 8, false);
        if(nfr > 8) nfr = 8;
        {   //the free ITCM slice: from the end of the payload image up to the live snapshot (ctrdk_api.h ITCM map)
            extern char __itcm_end__[];
            fr[nfr].lo = (u32)__itcm_end__;
            fr[nfr].hi = WD_LIVE_ADDR;
            CKLOG("free ITCM range: 0x%08lX-0x%08lX (payload image end to the live snapshot)\n", fr[nfr].lo, fr[nfr].hi - 1);
            nfr++;
        }
        for(u32 k = 0; k < nfr; k++) CKLOG("free ARM9 RAM range %lu: 0x%08lX-0x%08lX (computed from this firmware, UNVERIFIED beyond A0)\n", k, fr[k].lo, fr[k].hi - 1);
        if(!irqHookInstalled) CKLOG("modules in mode on need the IRQ hook (tick): none of them is loaded\n");
        if(firm->section[3].size != 0 || firm->section[3].offset != 0) { CKLOG("FIRM section 3 is in use: nothing is staged\n"); wantOn = false; }
    }

    WdMpu pmpu;
    ckPayloadMpu(&pmpu);
    u32 extmem = ISN3DS ? *(volatile u8 *)0x10000200 : 0;
    CKLOG("slot reach: payload MPU (Luma) region 3 reg 0x%08lX; CFG9_EXTMEMCNT9 now 0x%02lX (%s)\n", pmpu.reg[3], extmem, !ISN3DS ? "O3DS, no extra RAM" : (extmem & 1) ? "extra ARM9 RAM shown" : "extra ARM9 RAM hidden until Kernel9 starts");

    //Per module: final checks and the Kernel9 patches
    u32 nTake = 0, wantIdle = 0;
    CtrdkAlloc a2;          //grants of the modules really loaded, with the free range check
    a2.n = 0;
    for(u32 i = 0; i < nMods; i++)
    {
        CkMod *m = &mods[i];
        if(m->err != 0) continue;
        u32 pos[CTRDK_MOD_MAX_PATCHES], bad = 0;
        int e = ctrdkPatchCheck(&m->info, arm9Section, kernel9Size, pos, &bad);
        if(e != CTRDK_E_OK) { CKLOG("%s: REFUSED: %s (patch %lu)\n", m->name, ctrdkErrName(e), bad); m->err = e; continue; }
        for(u32 p = 0; p < m->info.h.patch_count; p++) CKLOG("%s: patch %lu matches once at K9 +0x%lX\n", m->name, p, pos[p]);

        u32 slo = m->info.h.load_addr, shi = slo + m->info.h.ram_bytes;
        int pr = wdMpuSpanRegion(&pmpu, slo, shi);
        bool itcm = CTRDK_IS_ITCM(slo);
        u32 dr = itcm ? 1 : 2;      //documented Kernel9 region that holds the slot: region 1 (ITCM, 32 KB) or region 2 (ARM9 RAM, 2 MB)
        bool k9doc = slo >= wdDocK9Region[dr].base && shi - 1 <= wdDocK9Region[dr].base + ((1u << wdDocK9Region[dr].lg) - 1);
        CKLOG("%s: slot 0x%08lX-0x%08lX: payload MPU %s; documented Kernel9 region %lu (3dbrew, %s, >=8.0.0-18) %s\n", m->name, slo, shi - 1,
              pr < 0 ? "NO region (the staged copy would data-abort)" : "mapped", dr, itcm ? "32 KB at 0x01FF8000" : "2 MB at 0x08000000",
              k9doc ? "covers it (data RW, exec)" : "does not cover it");
        if(pr < 0 && m->mode == CTRDK_MODE_ON)
        {
            CKLOG("%s: REFUSED: slot outside Luma's payload MPU; staging as FIRM section 3 is impossible. Needs a copy at run time after Kernel9 shows the extra RAM (not implemented)\n", m->name);
            m->err = CTRDK_E_SLOT;
            continue;
        }

        if(!k9doc && m->mode == CTRDK_MODE_ON)
        {
            CKLOG("%s: REFUSED: no documented Kernel9 region covers the slot; a slot is loaded only where a region is proven\n", m->name);
            m->err = CTRDK_E_SLOT;
            continue;
        }

        if(m->mode != CTRDK_MODE_ON) { CKLOG("%s: dry run: parsed and checked, NOT loaded\n", m->name); continue; }
        if(!wantOn || !irqHookInstalled) { CKLOG("%s: on mode but no IRQ hook or no staging: NOT loaded\n", m->name); continue; }
        e = ctrdkAllocGrant(&a2, &m->info, (const CtrdkRange *)fr, nfr, 1);
        if(e != CTRDK_E_OK) { CKLOG("%s: REFUSED: %s\n", m->name, ctrdkErrName(e)); m->err = e; continue; }
        e = ctrdkPatchApply(&m->info, arm9Section, kernel9Size, &bad);
        if(e != CTRDK_E_OK) { CKLOG("%s: REFUSED: %s (patch %lu)\n", m->name, ctrdkErrName(e), bad); m->err = e; continue; }
        m->take = true;
        nTake++;
        if(m->info.h.entry_idle != CTRDK_MOD_NONE) wantIdle = 1;
        CKLOG("%s: LOADED: %lu patches applied, RAM 0x%08lX+0x%lX\n", m->name, m->info.h.patch_count, m->info.h.load_addr, m->info.h.ram_bytes);
    }

    //Idle loop hook: planned for every parsed module (dry logs the site), written only for loaded modules in an A0_VERIFIED build
    bool anyIdle = wantIdle != 0;
    for(u32 i = 0; i < nMods && !anyIdle; i++) if(mods[i].err == 0 && mods[i].info.h.entry_idle != CTRDK_MOD_NONE) anyIdle = true;
    if(anyIdle)
    {
        CtrdkIdlePlan plan;
        u32 rej = 0;
        int rc = ctrdkPlanIdle((const u32 *)arm9Section, kernel9Address, kernel9Size, (u32)ctrdkIdleTramp, (u32)ctrdkIdleStub, &plan, &rej);
        CKLOG("idle hook: %lu WFI word(s) in Kernel9, %lu with a loop around them, %lu tight self-loop(s) (wfi; b wfi)\n", plan.nWfi, plan.nLoop, plan.nTight);
        if(rc != 0) CKLOG("idle hook: NO usable site (code %d: -1 no loop WFI, -2 several loops and not exactly one tight, -3 no usable window, -4 second word is a jump target, -5 decode mismatch; refused windows 0x%lX)\n", rc, rej);
        else
        {
            CKLOG("idle hook: chosen WFI at K9 0x%08lX (word 0x%08lX, %s), window %lu, entry words at 0x%08lX become 0x%08lX 0x%08lX, trampoline %lu words, return/jump target 0x%08lX\n",
                  plan.site, plan.wfiWord, plan.chosenTight ? "tight self-loop" : "only WFI with a loop", plan.window, plan.entry, plan.e0, plan.e1, plan.ntWords, plan.returnTarget);
            if(wantIdle && irqHookInstalled && CTRDK_A0_VERIFIED)
            {
                int ir = ctrdkInstallIdle((u32 *)arm9Section, kernel9Address, kernel9Size, ctrdkIdleTramp, (u32)ctrdkIdleTramp, (u32)ctrdkIdleStub, &plan);
                CKLOG("idle hook: %s (code %d)\n", ir == 0 ? "INSTALLED" : "install refused", ir);
            }
            else CKLOG("idle hook: NOT installed (%s)\n", !CTRDK_A0_VERIFIED ? "build is not A0_VERIFIED" : !wantIdle ? "no loaded module has an idle entry" : "no IRQ hook");
        }
    }

    //ITCM table and the staged FIRM section 3
    if(nTake != 0)
    {
        u32 lo = 0xFFFFFFFFu, hi = 0;
        for(u32 i = 0; i < nMods; i++)
        {
            if(!mods[i].take) continue;
            if(mods[i].info.h.load_addr < lo) lo = mods[i].info.h.load_addr;
            if(mods[i].info.h.load_addr + mods[i].info.h.ram_bytes > hi) hi = mods[i].info.h.load_addr + mods[i].info.h.ram_bytes;
        }
        u8 *img = (u8 *)CTRDK_STAGE_IMG;
        memset(img, 0, hi - lo);
        CtrdkItcmTab *t = &ctrdkTab;
        memset(t, 0, sizeof(*t));
        t->api.version = CTRDK_API_VERSION;
        t->api.loader_version = CTRDK_LOADER_VERSION;
        t->api.fcram_lo = 0x20000000u;
        t->api.fcram_hi = ISN3DS ? 0x30000000u : 0x28000000u;
        t->api.t2_ticks_per_ms = CTRDK_T2_KHZ_X1;
        t->api.flags = CTRDK_A0_VERIFIED;
        t->api.mcuReboot = ctrdkMcuReboot;
        t->api.flushDCache = ctrdkFlushAll;
        t->api.tab = t;
        for(u32 i = 0; i < nMods; i++)
        {
            if(!mods[i].take) continue;
            const CtrdkModHdr *h = &mods[i].info.h;
            memcpy(img + (h->load_addr - lo), mods[i].info.code, h->code_size);
            CtrdkItcmMod *im = &t->m[t->n++];
            im->id = h->module_id;
            im->entryInit = h->load_addr + h->entry_init;
            im->entryTick = h->entry_tick == CTRDK_MOD_NONE ? 0 : h->load_addr + h->entry_tick;
            im->entryIdle = h->entry_idle == CTRDK_MOD_NONE ? 0 : h->load_addr + h->entry_idle;
            im->tickTicks = (u16)ticksOfUs(mods[i].info.tickBudgetUs);
            im->idleTicks = (u16)ticksOfUs(mods[i].info.idleBudgetUs);
            u32 gap = (u32)im->idleTicks << CTRDK_IDLE_DUTY_SHIFT;
            im->idleGap = (u16)(gap > 0xFFFFu ? 0xFFFFu : gap);
            im->idleBudgetUs = (u16)mods[i].info.idleBudgetUs;
        }
        t->state = CTRDK_ST_PENDING;

        firm->section[3].offset = (u32)(img - (u8 *)firm);
        firm->section[3].address = (u8 *)lo;
        firm->section[3].size = hi - lo;
        firm->section[3].procType = 0;
        CKLOG("FIRM section 3: ARM9 RAM 0x%08lX-0x%08lX, %lu bytes staged at 0x%08lX, %lu module(s) in the ITCM table\n", lo, hi - 1, hi - lo, (u32)img, t->n);
    }
    else CKLOG("no module is loaded; Kernel9 got no module patches%s\n", irqHookInstalled ? " (the IRQ hook runs without modules)" : "");

    fileWrite(ckLog, CK_LOGPATH, ckLen);
    return 0;
}
