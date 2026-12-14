/* ARM9 heartbeat writer: the game side of the ARM9 hard-hang watchdog (docs/archive/ARM9_A0_RESULTS_20261205.md section 8,
 * docs/archive/ARM9_WATCHDOG_DESIGN.md sections 2.4 and 2.6, third_party/luma-watchdog patch 0009).
 *
 * Switch a9hb=1 (dev build, Debug mode only; default 0 = nothing here runs): once per second the game writes one byte
 * into the PXI_SYNC register of the ARM11 side, at VA 0x90163001 (PA 0x10163000 | 0x80000000, byte offset 1 = bits 8-15,
 * "byte sent to remote"; the ARM9 reads it as bits 0-7 of 0x10008000). Luma's pxi sysmodule writes the same byte with
 * *(vu8*)(0x1EC63000 + 1) (sysmodules/pxi/source/PXI.h REG_PXI_BYTE_SENT_TO_REMOTE), so the byte access is the right one.
 * Luma maps all physical memory below 0x30000000 at PA | 0x80000000 for every process (k11_extension main.c:90-99;
 * docs/archive/ARM9_CHANNEL_RESEARCH.md F4). That the GAME process may use this mapping is not proven (research T1): the guard below asks
 * svcQueryMemory first, as axiprobe.c does, and the feature turns itself off with one log line if the answer is no.
 *
 * Values: 0 = not started, 2..255 = heartbeat (2, 3, ... 255, 2, ...), 1 = clean exit. The ARM9 reader arms after two
 * different values, trips (MCU reboot) after N seconds without a change, and disarms for good on a 1.
 *
 * Switch a9hbstop=S: S seconds after the first write the writer stops (the game goes on): this is how the owner makes a
 * hang on purpose, with no soft hang of the game (the frames continue). 0 or absent = never. Read once at the start.
 * Switch a9hbforce=1: skip the svcQueryMemory guard and use the address anyway (a fault is then a normal crash report).
 *
 * Where it runs: tick() is called once per second from the crash library's monitor thread (plat/crash.c health_check; the
 * library calls it while the watchdog is armed, so not while a load holds the watchdog: a hold longer than the ARM9 limit
 * would trip the ARM9 watchdog; this is the intended meaning of "hung" for N seconds). No thread of its own.
 * HOME or sleep (gpuown's APT hook) and every exit path write 1: the process is suspended or gone, so no heartbeat can come.
 * The Rosalina menu also suspends the game without an APT hook: do not keep it open for more than the limit. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <3ds.h>

#include "plat/plat.h"
#include "plat_internal.h"

#define PXI_SYNC_VA 0x90163000u       /* SYNC word */
#define PXI_BYTE_VA 0x90163001u       /* bits 8-15: the byte sent to the ARM9 */
#define HB_FIRST    2u
#define HB_LAST     255u
#define HB_CLEAN    1u

static LightLock s_lock;
static volatile int s_on;            /* the writer works */
static volatile int s_dead;          /* a 1 was written: never write a heartbeat again */
static uint32_t s_value;             /* last value written, 0 = none */
static uint32_t s_ticks;             /* tick() calls = seconds since the start */
static uint32_t s_first_tick;        /* tick number of the first write */
static uint32_t s_stop_after;        /* a9hbstop, seconds, 0 = never */
static int s_stopped_logged;

static int span_rw(u32 va, u32 bytes) {
    MemInfo mi;
    PageInfo pi;
    Result r = svcQueryMemory(&mi, &pi, va);
    PLOG_I("[A9HB] query va %08lx: result %08lx base %08lx size %08lx perm %lx state %lx", (unsigned long)va, (unsigned long)r,
           R_SUCCEEDED(r) ? (unsigned long)mi.base_addr : 0ul, R_SUCCEEDED(r) ? (unsigned long)mi.size : 0ul,
           R_SUCCEEDED(r) ? (unsigned long)mi.perm : 0ul, R_SUCCEEDED(r) ? (unsigned long)mi.state : 0ul);
    return R_SUCCEEDED(r) && mi.base_addr <= va && mi.base_addr + mi.size >= va + bytes &&
           (mi.perm & (MEMPERM_READ | MEMPERM_WRITE)) == (MEMPERM_READ | MEMPERM_WRITE) && mi.state != MEMSTATE_FREE;
}

void plat_a9hb_init(void) {
    if (PLAT_RETAIL_BUILD || !plat_is_dev_build() || !plat_debug() || plat_switch_int("a9hb", 0) <= 0) {
        return;
    }
    LightLock_Init(&s_lock);
    int n = plat_switch_int("a9hbstop", 0);
    s_stop_after = n > 0 ? (uint32_t)n : 0u;
    if (plat_switch_int("a9hbforce", 0) > 0) {
        PLOG_W("[A9HB] a9hbforce=1: the svcQueryMemory guard is skipped");
    } else if (!span_rw(PXI_SYNC_VA, 4)) {
        PLOG_I("[A9HB] the PXI register at %08lx is not mapped read/write for this process: heartbeat off, the game runs on",
               (unsigned long)PXI_SYNC_VA);
        return;
    }
    /* The first read: what is in the register now. Expected after boot: byte 1 (bits 8-15) = 2, the last value of the pxi
     * sysmodule's start handshake (Luma sysmodules/pxi/source/main.c lines 77 and 83). */
    uint32_t sync = *(volatile const uint32_t*)PXI_SYNC_VA;
    PLOG_I("[A9HB] PXI_SYNC (ARM11 side, VA %08lx) = %08lx before the first write (bits 8-15 = byte to the ARM9 = %lu, bits 0-7 = byte from it = %lu)",
           (unsigned long)PXI_SYNC_VA, (unsigned long)sync, (unsigned long)((sync >> 8) & 0xFFu), (unsigned long)(sync & 0xFFu));
    s_on = 1;
    PLOG_I("[A9HB] on: one value per second at VA %08lx, stop after %lu s (0 = never)", (unsigned long)PXI_BYTE_VA,
           (unsigned long)s_stop_after);
}

int plat_a9hb_on(void) { return s_on; }

/* Once per second (the monitor thread). */
void plat_a9hb_tick(void) {
    if (!s_on) {
        return;
    }
    s_ticks++;
    if (s_stop_after != 0 && s_value != 0 && s_ticks - s_first_tick >= s_stop_after) {
        if (!s_stopped_logged) {
            s_stopped_logged = 1;
            PLOG_W("[A9HB] a9hbstop: no more heartbeat after %lu s (last value %lu); the game goes on, the ARM9 watchdog should trip",
                   (unsigned long)s_stop_after, (unsigned long)s_value);
        }
        return;
    }
    LightLock_Lock(&s_lock);
    if (!s_dead) {
        s_value = (s_value < HB_FIRST || s_value >= HB_LAST) ? HB_FIRST : s_value + 1u;
        *(volatile uint8_t*)PXI_BYTE_VA = (uint8_t)s_value;
        if (s_first_tick == 0) {
            s_first_tick = s_ticks;
            uint32_t sync = *(volatile const uint32_t*)PXI_SYNC_VA;
            PLOG_I("[A9HB] first heartbeat written: %lu; PXI_SYNC reads %08lx (bits 8-15 should be %lu)", (unsigned long)s_value,
                   (unsigned long)sync, (unsigned long)s_value);
        } else if (s_value % 60u == 0) {
            PLOG_I("[A9HB] heartbeat value %lu (second %lu)", (unsigned long)s_value, (unsigned long)(s_ticks - s_first_tick));
        }
    }
    LightLock_Unlock(&s_lock);
}

/* Write the clean-exit value and never a heartbeat again. Idempotent; any thread. */
static void write_clean(const char* why) {
    if (!s_on) {
        return;
    }
    LightLock_Lock(&s_lock);
    int first = !s_dead;
    s_dead = 1;
    *(volatile uint8_t*)PXI_BYTE_VA = (uint8_t)HB_CLEAN;
    LightLock_Unlock(&s_lock);
    if (first) {
        uint32_t sync = *(volatile const uint32_t*)PXI_SYNC_VA;
        PLOG_I("[A9HB] %s: wrote 1 (clean exit, the ARM9 watchdog disarms); PXI_SYNC reads %08lx", why, (unsigned long)sync);
    }
}

void plat_a9hb_exit(void) { write_clean("exit"); }

/* HOME or sleep begins (on = 1): the process is suspended, so no heartbeat can come: disarm. It stays disarmed. */
void plat_a9hb_pause(int on) {
    if (on) {
        write_clean("HOME/sleep");
    }
}
