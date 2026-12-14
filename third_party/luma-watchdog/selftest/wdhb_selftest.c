/* Host self-test for src/wdhb.h and the trip record layout (GPLv3, part of the ctrdk-wd modification of Luma3DS, patch 0009).
   build.sh compiles and runs it before the Luma build; a failure stops the build.
   It checks the heartbeat reader state machine of the ARM9 hard-hang watchdog (docs/archive/ARM9_WATCHDOG_DESIGN.md 2.4 and 2.6):
   arm, trip, disarm on 1, disarm on 0 after armed, no arm on a constant value, wrap of the writer values, time wrap. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t u32;
typedef int32_t s32;

#include "../src/wdprobe_a0.h"      /* includes wdhb.h */

static int fails, checks;
#define CHECK(c, ...) do { checks++; if(!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while(0)

#define S   WDHB_UNITS_PER_S
#define LIM (20u * WDHB_UNITS_PER_S)

/* The writer of the game, once per second (game side, port3ds/plat/a9hb.c): 2, 3, ... 255, then 2 again. The design text "v = (v % 254) + 2"
   gives only even values from 0 (2, 4, ... 254, 2); the reader accepts any change, so both work, and the game uses the +1 form (range 2..255). */
static u32 writerNext(u32 v) { return (v < 2u || v >= 255u) ? 2u : v + 1u; }

static void initH(WdHb *h) { memset(h, 0, sizeof(*h)); }

/* Feed the same byte every second from t0 for n seconds; returns the second at which the reader tripped, or 0. */
static u32 feedConst(WdHb *h, u32 byte, u32 t0s, u32 n)
{
    for(u32 i = 0; i < n; i++)
        if(wdHbStep(h, byte, (t0s + i) * S, LIM)) return t0s + i;
    return 0;
}

static void testArmAndTrip(void)
{
    WdHb h;
    initH(&h);
    /* the writer starts at 0 and writes 2, 4, ...: first value is the baseline, the second arms */
    CHECK(wdHbStep(&h, 0, 0, LIM) == 0 && h.state == WDHB_WAIT, "byte 0 at the start: waiting");
    CHECK(wdHbStep(&h, 2, 1 * S, LIM) == 0 && h.state == WDHB_WAIT && h.last == 2 && h.distinct == 1, "first value is a baseline only");
    CHECK(wdHbStep(&h, 2, 2 * S, LIM) == 0 && h.state == WDHB_WAIT, "the same value again does not arm");
    CHECK(wdHbStep(&h, 4, 3 * S, LIM) == 0 && h.state == WDHB_ARMED && h.armedAt == 3 * S, "two different values arm");

    /* the writer stops at second 3: the last change was at 3 s, so the trip is at 23 s, not before */
    u32 trip = feedConst(&h, 4, 4, 100);
    CHECK(trip == 23, "trip at the last change + 20 s: got second %u", trip);
    CHECK(h.state == WDHB_TRIPPED && h.last == 4, "state tripped, last value kept");
    CHECK(wdHbStep(&h, 4, 100 * S, LIM) == 0 && h.state == WDHB_TRIPPED, "trip is reported once");
    CHECK(wdHbStep(&h, 6, 101 * S, LIM) == 0 && h.state == WDHB_TRIPPED, "a later change does not undo a trip");

    /* the trip time is counted from the last change, and every change restarts it */
    initH(&h);
    wdHbStep(&h, 2, 0, LIM); wdHbStep(&h, 4, S, LIM);
    CHECK(h.state == WDHB_ARMED, "armed");
    CHECK(wdHbStep(&h, 4, S + LIM - 1, LIM) == 0, "one tick before the limit: no trip");
    CHECK(wdHbStep(&h, 6, S + LIM - 1, LIM) == 0 && h.lastChange == S + LIM - 1, "a change restarts the time");
    CHECK(wdHbStep(&h, 6, S + LIM - 1 + LIM - 1, LIM) == 0, "again one tick short");
    CHECK(wdHbStep(&h, 6, S + LIM - 1 + LIM, LIM) == 1, "exactly at the limit: trip");

    /* a watchdog that is armed must survive any number of normal seconds */
    initH(&h);
    u32 v = 0, trips = 0;
    for(u32 t = 0; t < 5000; t++)
    {
        v = writerNext(v);                      /* the writer writes once per second */
        trips += (u32)wdHbStep(&h, v, t * S, LIM);
    }
    CHECK(trips == 0 && h.state == WDHB_ARMED, "5000 s of heartbeat: no trip");
}

static void testNoArmConstant(void)
{
    WdHb h;
    initH(&h);
    CHECK(feedConst(&h, 2, 0, 3000) == 0 && h.state == WDHB_WAIT, "a constant 2 (the pxi handshake value) never arms and never trips");
    initH(&h);
    CHECK(feedConst(&h, 0, 0, 3000) == 0 && h.state == WDHB_WAIT, "a constant 0 never arms");
    initH(&h);
    CHECK(feedConst(&h, 255, 0, 3000) == 0 && h.state == WDHB_WAIT, "a constant 255 never arms");
    /* two values that alternate once only: 2, 3 arms (two different values); documented rule */
    initH(&h);
    wdHbStep(&h, 2, 0, LIM); wdHbStep(&h, 3, S, LIM);
    CHECK(h.state == WDHB_ARMED, "2 then 3 arms");
}

static void testDisarm(void)
{
    WdHb h;
    /* clean exit: 1 after armed disarms forever */
    initH(&h);
    wdHbStep(&h, 2, 0, LIM); wdHbStep(&h, 4, S, LIM);
    CHECK(h.state == WDHB_ARMED, "armed");
    CHECK(wdHbStep(&h, 1, 2 * S, LIM) == 0 && h.state == WDHB_OFF && h.offReason == WDHB_OFF_CLEAN, "1 after armed: off (clean exit)");
    CHECK(feedConst(&h, 1, 3, 1000) == 0 && h.state == WDHB_OFF, "no trip after a clean exit");
    wdHbStep(&h, 6, 2000 * S, LIM); wdHbStep(&h, 8, 2001 * S, LIM);
    CHECK(h.state == WDHB_OFF, "off forever: new heartbeat values do not arm again");

    /* 0 after armed: module restart, off forever */
    initH(&h);
    wdHbStep(&h, 2, 0, LIM); wdHbStep(&h, 4, S, LIM);
    CHECK(wdHbStep(&h, 0, 2 * S, LIM) == 0 && h.state == WDHB_OFF && h.offReason == WDHB_OFF_ZERO, "0 after armed: off");
    CHECK(feedConst(&h, 0, 3, 1000) == 0 && h.state == WDHB_OFF, "no trip after the byte went to 0");
    wdHbStep(&h, 6, 2000 * S, LIM); wdHbStep(&h, 8, 2001 * S, LIM);
    CHECK(h.state == WDHB_OFF, "off forever after 0");

    /* 1 and 0 while waiting: only reset the baseline (the pxi sysmodule sends 1 then 2 at boot, then 0 at its start) */
    initH(&h);
    wdHbStep(&h, 1, 0, LIM); wdHbStep(&h, 2, S, LIM);
    CHECK(h.state == WDHB_WAIT && h.last == 2 && h.distinct == 1, "boot handshake 1, 2: waiting, baseline 2");
    wdHbStep(&h, 1, 2 * S, LIM);
    CHECK(h.state == WDHB_WAIT && h.last == 0 && h.distinct == 0, "1 while waiting resets the baseline");
    wdHbStep(&h, 6, 3 * S, LIM);
    CHECK(h.state == WDHB_WAIT, "one value after the reset is a baseline again");
    wdHbStep(&h, 0, 4 * S, LIM);
    wdHbStep(&h, 8, 5 * S, LIM);
    CHECK(h.state == WDHB_WAIT && h.last == 8 && h.distinct == 1, "0 while waiting resets the baseline");
    wdHbStep(&h, 10, 6 * S, LIM);
    CHECK(h.state == WDHB_ARMED, "armed after two new values");

    /* a game that is stalled before it armed does not trip: no heartbeat, no watchdog */
    initH(&h);
    CHECK(feedConst(&h, 0, 0, 100000) == 0 && h.state == WDHB_WAIT, "no heartbeat at all: never trips");
}

static void testWrapAndTimeWrap(void)
{
    WdHb h;
    /* writer value wrap: 254 -> 2 and 255 -> 3 are changes like any other (values stay in 2..255, never 0 or 1) */
    u32 v = 0, min = 255, max = 0;
    for(u32 i = 0; i < 1000; i++)
    {
        v = writerNext(v);
        if(v < min) min = v;
        if(v > max) max = v;
    }
    CHECK(min == 2 && max == 255, "writer range: %u..%u", min, max);
    CHECK(writerNext(255) == 2 && writerNext(254) == 255 && writerNext(0) == 2 && writerNext(2) == 3, "255 -> 2 (wrap), 254 -> 255, 0 -> 2");
    /* the design formula, even values only, also arms and keeps the reader alive */
    {
        u32 w = 0, trips = 0;
        initH(&h);
        for(u32 t = 0; t < 2000; t++) { w = (w % 254u) + 2u; trips += (u32)wdHbStep(&h, w, t * S, LIM); }
        CHECK(trips == 0 && h.state == WDHB_ARMED, "design formula (v %% 254) + 2: reader stays armed, no trip");
    }
    /* a full wrap of the +1 writer: 255 then 2 must be seen as a change at every wrap */
    initH(&h);
    {
        u32 w = 0, trips = 0;
        for(u32 t = 0; t < 3000; t++) { w = writerNext(w); trips += (u32)wdHbStep(&h, w, t * S, LIM); }
        CHECK(trips == 0 && h.state == WDHB_ARMED && h.changes > 2900, "+1 writer over 3000 s (about 11 wraps): no trip, %u changes", h.changes);
    }

    initH(&h);
    wdHbStep(&h, 254, 0, LIM);
    wdHbStep(&h, 255, S, LIM);
    CHECK(h.state == WDHB_ARMED, "254 then 255 arms");
    CHECK(wdHbStep(&h, 2, 2 * S, LIM) == 0 && h.lastChange == 2 * S && h.state == WDHB_ARMED, "255 then 2 (wrap) is a change");

    /* time counter wrap (u32): the difference stays right */
    initH(&h);
    u32 t0 = 0xFFFFFFF0u - 3u * S;
    wdHbStep(&h, 2, t0, LIM);
    wdHbStep(&h, 4, t0 + S, LIM);
    CHECK(h.state == WDHB_ARMED, "armed near the u32 wrap");
    CHECK(wdHbStep(&h, 4, t0 + S + LIM - 1, LIM) == 0, "no trip one tick early across the wrap");
    CHECK(wdHbStep(&h, 4, t0 + S + LIM, LIM) == 1, "trip on time across the wrap");

    /* the byte argument is masked to 8 bits (PXI_SYNC is a 32 bit word; bits 8-31 are other fields) */
    initH(&h);
    wdHbStep(&h, 0xAB02u, 0, LIM);
    CHECK(h.raw == 2 && h.last == 2, "only bits 0-7 count");
}

static void testParse(void)
{
    CHECK(wdParseWd("arm wd", 6) == 20, "arm wd -> 20 s");
    CHECK(wdParseWd("wd", 2) == 20, "wd -> 20 s");
    CHECK(wdParseWd("ARM WD30\n", 9) == 30, "WD30 -> 30 s, any case");
    CHECK(wdParseWd("arm wd5", 7) == 5 && wdParseWd("arm wd120", 9) == 120, "5 and 120 are the limits");
    CHECK(wdParseWd("arm wd4", 7) == 0 && wdParseWd("arm wd121", 9) == 0 && wdParseWd("arm wd0", 7) == 0, "out of range: no watchdog");
    CHECK(wdParseWd("arm wdx", 7) == 0 && wdParseWd("arm wd1x", 8) == 0 && wdParseWd("arm wd123456", 12) == 0, "not a number: no watchdog");
    CHECK(wdParseWd("arm", 3) == 0 && wdParseWd("", 0) == 0 && wdParseWd("dry", 3) == 0, "plain arm, empty, dry: no watchdog");
    CHECK(wdParseWd("arm  \t wd10\r\n", 13) == 10, "white space");
    CHECK(wdParseWd("wdog", 4) == 0 && wdParseWd("wdd", 3) == 0, "other words with the prefix wd");
    CHECK(wdParseLed("arm wd led", 10) == 1 && wdParseLed("LED arm", 7) == 1 && wdParseLed("arm\tLed\n", 9) == 1, "word led, any case");
    CHECK(wdParseLed("arm wd", 6) == 0 && wdParseLed("arm", 3) == 0 && wdParseLed("", 0) == 0 && wdParseLed("dry", 3) == 0, "no led word: no LED probe (default)");
    CHECK(wdParseLed("arm leds", 8) == 0 && wdParseLed("arm le", 6) == 0 && wdParseLed("arm xled", 8) == 0 && wdParseLed("armled", 6) == 0, "other words with led inside");
    CHECK(wdParseWd("arm wd led", 10) == 20 && wdParseWd("arm led wd30", 12) == 30, "led does not disturb wd parsing");
}

static void testRecord(void)
{
    /* layout of the trip record and its place in FCRAM */
    CHECK(sizeof(WdLive) <= 256,"WdLive %u bytes must fit the 256 byte snapshot area", (unsigned)sizeof(WdLive));
    CHECK(sizeof(WdTrip) % 4 == 0 && offsetof(WdTrip, lastValue) == 16 && offsetof(WdTrip, live) == 64, "WdTrip layout: size %u, lastValue at %u, live at %u",
          (unsigned)sizeof(WdTrip), (unsigned)offsetof(WdTrip, lastValue), (unsigned)offsetof(WdTrip, live));
    CHECK(WD_TRIP_MAGIC0 != 0xDEADC0DEu && WD_TRIP_MAGIC1 != 0xDEADCAFEu, "the magic words differ from Luma's exception dump magic");
    /* Luma's dump: 0x25000000, header 40 bytes + 68 + 48 code + stack up to 0x1000 + ARM9 memory 0x180000 */
    u32 lumaEnd = 0x25000000u + 40u + 68u + 48u + 0x1000u + 0x180000u;
    CHECK(WD_TRIP_ADDR >= lumaEnd + 0x100000u && WD_TRIP_ADDR + sizeof(WdTrip) <= 0x28000000u && (WD_TRIP_ADDR & 0x1F) == 0,
          "trip record 0x%08X is above Luma's largest dump end 0x%08X, inside O3DS FCRAM, 32 byte aligned", (unsigned)WD_TRIP_ADDR, (unsigned)lumaEnd);

    /* checksum: detects a changed word and a missing word */
    WdTrip t;
    memset(&t, 0, sizeof(t));
    t.lastValue = 66; t.armedAt = 1000; t.tripAt = 5000; t.limit = LIM;
    u32 s1 = wdTripSum((const volatile u32 *)&t.lastValue, (sizeof(WdTrip) - 16) / 4);
    t.live.wd.hb.last = 66;
    u32 s2 = wdTripSum((const volatile u32 *)&t.lastValue, (sizeof(WdTrip) - 16) / 4);
    CHECK(s1 != s2, "checksum covers the embedded snapshot");
    t.live.wd.hb.last = 0;
    CHECK(wdTripSum((const volatile u32 *)&t.lastValue, (sizeof(WdTrip) - 16) / 4) == s1, "checksum is repeatable");
    CHECK(wdTripSum((const volatile u32 *)&t.lastValue, (sizeof(WdTrip) - 16) / 4 - 1) != s1, "checksum covers the last word");
}

int main(void)
{
    testArmAndTrip();
    testNoArmConstant();
    testDisarm();
    testWrapAndTimeWrap();
    testParse();
    testRecord();
    printf("wdhb selftest: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
