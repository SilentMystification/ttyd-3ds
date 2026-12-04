/* ctrdk-loader (GPLv3). Part of the modified Luma3DS build in third_party/luma-watchdog: MODIFIED VERSION, NOT the
   original Luma3DS; do not report problems with it to the Luma3DS authors. See LICENSE-GPLv3.

   ITCM side of the loader: the tick dispatcher (called by wdprobeIrqC for every timer 3 IRQ), the idle dispatcher
   (called by the stub in ctrdk_asm.s from the hooked Kernel9 idle loop), the restricted MCU write and the clock.

   Everything in this file lives in ITCM (linker.ld). Rules, checked by build.sh on the disassembly: no call to code
   outside ITCM except the modules themselves (blx through a register), no libc, no divide, no memset/memcpy. */

#include "types.h"
#include "i2c.h"
#include "ctrdk_api.h"

#define T2_VAL (*(vu16 *)0x10003008)
#define T2_CNT (*(vu16 *)0x1000300A)

#define MCU_REGS       ((vu8 *)0x10144000)     /* ARM9 I2C bus 2: data at +0, control at +1 (see i2c.c) */
#define MCU_DEV_ADDR   0x4A
#define I2C_SPIN       200000u

CtrdkItcmTab ctrdkTab;                         /* ITCM .bss; written at patch time (ctrdk_loader.c) */

/* Restricted MCU register write: no I2C IRQ enable bit (the ARM11 i2c service does not expect IRQs from us). Waits for
   a free bus first: 'force' = go on after the wait ran out (a hung ARM11 may have left a transfer open: the reboot path).
   1 = every byte acknowledged, 0 = failed. */
u32 ctrdkMcuWrite(u32 reg, const volatile u8 *buf, u32 n, u32 force)
{
    vu8 *data = MCU_REGS, *cnt = MCU_REGS + 1;
    u32 i;

    for(i = 0; i < I2C_SPIN && (*cnt & I2C_ENABLE); i++);
    if(i == I2C_SPIN && !force) return 0;

    *data = MCU_DEV_ADDR;
    *cnt = I2C_ENABLE | I2C_START;
    for(i = 0; i < I2C_SPIN && (*cnt & I2C_ENABLE); i++);
    if(i == I2C_SPIN) return 0;
    if(!I2C_GET_ACK(*cnt)) goto fail;

    *data = (u8)reg;
    *cnt = I2C_ENABLE | I2C_DIRE_WRITE;
    for(i = 0; i < I2C_SPIN && (*cnt & I2C_ENABLE); i++);
    if(i == I2C_SPIN) return 0;
    if(!I2C_GET_ACK(*cnt)) goto fail;

    for(u32 k = 0; k < n; k++)
    {
        *data = buf[k];
        *cnt = I2C_ENABLE | I2C_DIRE_WRITE | (k == n - 1 ? I2C_STOP : 0);
        for(i = 0; i < I2C_SPIN && (*cnt & I2C_ENABLE); i++);
        if(i == I2C_SPIN) return 0;
        if(!I2C_GET_ACK(*cnt)) goto fail;
    }
    return 1;

fail:
    *cnt = I2C_ENABLE | I2C_ERROR | I2C_STOP;
    return 0;
}

/* MCU register 0x20 bit 2 = reboot. Three tries; if the write goes through the console resets while we wait. */
u32 ctrdkMcuReboot(void)
{
    volatile u8 val = 1u << 2;
    for(u32 t = 0; t < 3; t++)
        if(ctrdkMcuWrite(0x20, &val, 1, 1))
        {
            for(vu32 w = 0; w < 0x1000000u; w++);
            return 0;
        }
    return 0;
}

/* Boot ROM helper Luma's own exception handler uses: cleans the D-cache and waits for all transfers. */
void ctrdkFlushAll(void)
{
    ((void (*)(void))0xFFFF0830)();
}

/* First tick: own timer 2 (only if nobody else runs it), then init every module once. */
static void ctrdkStart(void)
{
    if(T2_CNT & 0x80)
    {
        ctrdkTab.state = CTRDK_ST_FAILED;
        ctrdkTab.failReason = 1;
        return;
    }
    T2_CNT = 0;
    T2_VAL = 0;
    T2_CNT = 0x81;                                 /* enable, prescaler F/64 = 1047 kHz */
    ctrdkTab.state = CTRDK_ST_RUNNING;
    for(u32 i = 0; i < ctrdkTab.n; i++)
    {
        CtrdkItcmMod *m = &ctrdkTab.m[i];
        m->lastIdle = T2_VAL;
        if(m->entryInit != 0 && ((u32 (*)(const CtrdkApi *))m->entryInit)(&ctrdkTab.api) != 0)
        {
            m->dead = 1;
            ctrdkTab.failReason = 2;
        }
    }
}

/* One call per timer 3 IRQ (CTRDK_TICK_PERIOD_MS), IRQs masked. */
void ctrdkTick(void)
{
    if(ctrdkTab.state == CTRDK_ST_PENDING) ctrdkStart();
    if(ctrdkTab.state != CTRDK_ST_RUNNING) return;

    for(u32 i = 0; i < ctrdkTab.n; i++)
    {
        CtrdkItcmMod *m = &ctrdkTab.m[i];
        if(m->dead || m->entryTick == 0) continue;
        if(m->skipTick) { m->skipTick--; continue; }

        u16 t0 = T2_VAL;
        ((void (*)(void))m->entryTick)();
        u16 dt = (u16)(T2_VAL - t0);

        m->tickCalls++;
        if(dt > m->worstTick) m->worstTick = dt;
        if(dt > m->tickTicks)
        {
            m->tickOverruns++;
            m->skipTick = 1;                       /* skip the next tick */
            if(++m->consec >= CTRDK_OVERRUN_LIMIT) m->dead = 1;
        }
        else m->consec = 0;
    }
}

/* From the Kernel9 idle loop, before its WFI (stub in ctrdk_asm.s). */
void ctrdkIdleC(void)
{
    if(ctrdkTab.state != CTRDK_ST_RUNNING) return;

    for(u32 i = 0; i < ctrdkTab.n; i++)
    {
        CtrdkItcmMod *m = &ctrdkTab.m[i];
        if(m->dead || m->entryIdle == 0) continue;
        if(m->skipIdle) { m->skipIdle--; continue; }

        u16 t0 = T2_VAL;
        if((u16)(t0 - m->lastIdle) < m->idleGap) continue;      /* duty cap: 25 % */
        m->lastIdle = t0;

        //IRQs off while the module works: tick() (timer IRQ) and idle() share the module's state, they must not interleave.
        //The cost is an IRQ latency of at most the idle budget.
        u32 cpsr;
        __asm__ volatile("mrs %0, cpsr" : "=r"(cpsr));
        __asm__ volatile("msr cpsr_c, %0" :: "r"(cpsr | 0x80u) : "memory");
        ((void (*)(u32))m->entryIdle)(m->idleBudgetUs);
        __asm__ volatile("msr cpsr_c, %0" :: "r"(cpsr) : "memory");
        u16 dt = (u16)(T2_VAL - t0);

        m->idleCalls++;
        if(dt > m->worstIdle) m->worstIdle = dt;
        if(dt > m->idleTicks)
        {
            m->idleOverruns++;
            m->skipIdle = 8;
            if(++m->consec >= CTRDK_OVERRUN_LIMIT) m->dead = 1;
        }
        else m->consec = 0;
    }
}
