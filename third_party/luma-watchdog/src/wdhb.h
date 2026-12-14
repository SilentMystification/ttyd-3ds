/* Heartbeat reader state machine of the ARM9 hard-hang watchdog (GPLv3, part of the ctrdk-wd modification of Luma3DS).
   MODIFIED VERSION: this file is NOT part of the original Luma3DS. Do not report problems with it to the Luma3DS authors.

   Pure C. The ITCM hook (wdprobe.c, patch 0009) and the host self-test (selftest/wdhb_selftest.c) include this same file.
   The caller defines u32 before the include (Luma: types.h, host: stdint).

   Protocol: docs/archive/ARM9_WATCHDOG_DESIGN.md sections 2.4 and 2.6, with one change (marked CHANGE below).
   The byte is the PXI_SYNC byte that the ARM11 sends to the ARM9 (ARM9 view: bits 0-7 of 0x10008000). The writer is the game:
     0        disarmed (value after boot ROM and after the pxi sysmodule resets the register)
     2..255   heartbeat: the writer changes the value once per second (the game: 2, 3, ... 255, 2, ...; the design text
              "v = (v % 254) + 2" gives even values only, the reader accepts any change)
     1        clean exit
   The reader sees the byte every time the ARM9 IRQ hook runs. Time is a count of ticks of ARM9 timer 2 at F/1024
   (67027964 Hz / 1024 = 65456.6 Hz, 3dbrew TIMER_Registers, quoted in docs/archive/ARM9_A0_RESULTS_20261205.md 5.2 item 3). */
#ifndef WDHB_H
#define WDHB_H

#define WDHB_UNITS_PER_S   65457u      /* timer ticks per second at F/1024 (65456.6) */
#define WDHB_DEFAULT_S     20u         /* design: N = 20 s, longer than the longest loading screen the game's own wdog feeds */
#define WDHB_MIN_S         5u
#define WDHB_MAX_S         120u

enum { WDHB_WAIT = 0, WDHB_ARMED = 1, WDHB_OFF = 2, WDHB_TRIPPED = 3 };
enum { WDHB_OFF_NONE = 0, WDHB_OFF_CLEAN = 1, WDHB_OFF_ZERO = 2 };

typedef struct
{
    u32 state;         /* WDHB_* */
    u32 last;          /* last value >= 2 that was seen, 0 = none yet */
    u32 distinct;      /* different values >= 2 seen while waiting (arms at 2) */
    u32 lastChange;    /* time of the last change of the byte */
    u32 armedAt;       /* time when the reader armed */
    u32 offReason;     /* WDHB_OFF_* */
    u32 changes;       /* changes seen while armed (information only) */
    u32 raw;           /* the last byte seen, any value */
} WdHb;

/* One step. byte = the PXI_SYNC byte, now = time in timer ticks, limit = trip time in timer ticks.
   Returns 1 once, when the state becomes WDHB_TRIPPED. */
static inline __attribute__((always_inline)) int wdHbStep(WdHb *h, u32 byte, u32 now, u32 limit)
{
    byte &= 0xFFu;
    h->raw = byte;
    if(h->state >= WDHB_OFF) return 0;

    if(byte == 1u)
    {
        if(h->state == WDHB_ARMED)
        {
            h->state = WDHB_OFF;                  /* clean exit: disarmed forever */
            h->offReason = WDHB_OFF_CLEAN;
        }
        else
        {
            /* CHANGE: before the reader is armed, a 1 is not a clean exit. The pxi sysmodule sends 1 and then 2 at boot
               (Luma3DS sysmodules/pxi/source/main.c lines 77 and 83), so a 1 is normal at the start. It only resets the baseline. */
            h->last = 0;
            h->distinct = 0;
        }
        return 0;
    }

    if(byte == 0u)
    {
        if(h->state == WDHB_ARMED)
        {
            h->state = WDHB_OFF;                  /* 0 after armed: the module restarted or reset the register: disarmed forever */
            h->offReason = WDHB_OFF_ZERO;
        }
        else
        {
            h->last = 0;
            h->distinct = 0;
        }
        return 0;
    }

    if(h->state == WDHB_WAIT)
    {
        if(h->last == 0u)
        {
            h->last = byte;                       /* first value: the baseline, not yet a change */
            h->distinct = 1;
            h->lastChange = now;
        }
        else if(byte != h->last)
        {
            h->last = byte;
            h->lastChange = now;
            if(++h->distinct >= 2u)
            {
                h->state = WDHB_ARMED;            /* two different values >= 2: the writer is alive */
                h->armedAt = now;
            }
        }
        return 0;
    }

    /* armed */
    if(byte != h->last)
    {
        h->last = byte;
        h->lastChange = now;
        h->changes++;
        return 0;
    }
    if(now - h->lastChange >= limit)
    {
        h->state = WDHB_TRIPPED;
        return 1;
    }
    return 0;
}

/* Content of the flag file sdmc:/luma/watchdog_probe. Returns the trip time in seconds if a whitespace separated word
   "wd" (20 s) or "wdNN" (NN = 5..120 s) is present (any case), else 0. An out of range number gives 0 (no watchdog).
   The caller also needs the word "arm" (wdParseMode); "wd" alone is a dry run. */
static inline u32 wdParseWd(const char *s, u32 len)
{
    u32 i = 0, sec = 0;
    while(i < len)
    {
        while(i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n' || s[i] == 0)) i++;
        u32 st = i;
        while(i < len && !(s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n' || s[i] == 0)) i++;
        u32 n = i - st;
        if(n >= 2 && n <= 5 && (s[st] | 0x20) == 'w' && (s[st + 1] | 0x20) == 'd')
        {
            if(n == 2) { sec = WDHB_DEFAULT_S; continue; }
            u32 v = 0, ok = 1;
            for(u32 k = 2; k < n; k++)
            {
                if(s[st + k] < '0' || s[st + k] > '9') { ok = 0; break; }
                v = v * 10 + (u32)(s[st + k] - '0');
            }
            if(ok && v >= WDHB_MIN_S && v <= WDHB_MAX_S) sec = v;
            else return 0;
        }
    }
    return sec;
}

/* Patch 0010: the word "led" (any case) in the flag file asks for the timer 3 LED probe. Without it the probe never touches timer 3 or IRQ 11
   (arm boot 1: Kernel9 uses timer 3 with the same control word, the probe swallowed its IRQs and the game did not start). */
static inline u32 wdParseLed(const char *s, u32 len)
{
    u32 i = 0, led = 0;
    while(i < len)
    {
        while(i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n' || s[i] == 0)) i++;
        u32 st = i;
        while(i < len && !(s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n' || s[i] == 0)) i++;
        if(i - st == 3 && (s[st] | 0x20) == 'l' && (s[st + 1] | 0x20) == 'e' && (s[st + 2] | 0x20) == 'd') led = 1;
    }
    return led;
}

#endif
