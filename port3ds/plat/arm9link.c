/* The ARM9 coprocessor channel, game side (libs/ctr-devkit/arm9link; docs/archive/ARM9_COPROCESSOR_DESIGN.md).
 *
 * Switch arm9link=1: a development build in Debug mode allocates the control block at boot, the loops beat their
 * heartbeats, the game thread writes one frame record per frame, gpuown and the watchdog hold set the pause flag, and
 * the exit controller zeroes the magic at E8 start. Switch a9log=1 (needs arm9link=1): while an ARM9 module answers
 * (a9l_present), plat_vlog writes a binary record instead of formatting; a line it cannot record (%s, 64-bit, more
 * than 6 arguments), a dropped record and every line when no ARM9 answers go the text way. a9lsim=1 makes the client
 * play the ARM9 (tests without one; the binary log lines then replace the text lines). All default to 0; Debug
 * mode off = nothing here runs (no block, every call returns at its first compare).
 */
#include <stdarg.h>

#include <3ds.h>

#include "ctrdk/arm9link.h"
#include "plat/plat.h"
#include "plat_internal.h"

#define STATS_FRAMES 600u /* one stats line per this many frames */

static int s_on, s_log;
static unsigned s_pause_bits;
static u64 s_last_tick;
static u32 s_last_present;

void plat_a9l_init(void) {
    if (PLAT_RETAIL_BUILD || !plat_is_dev_build() || !plat_debug() || plat_switch_int("arm9link", 0) <= 0) {
        return;
    }
    A9lConfig cfg = A9L_CONFIG_DEFAULT;
    if (plat_switch_int("a9lhang", 0) > 0) { /* 0: dry (status only); 1: dump + reboot (owner-attended) */
        cfg.flags = (cfg.flags & ~(u32)A9L_F_HANG_DRY) | A9L_F_HANG_DUMP;
    }
    int r = a9l_init(&cfg);
    if (r != 0) {
        PLOG_W("a9l: init failed (%d)", r);
        return;
    }
    s_on = 1;
    if (plat_switch_int("a9lsim", 0) > 0) {
        a9l_sim_arm9(1); /* no ARM9 here (Azahar): the client plays one, to exercise the record paths and measure the cost */
    }
    s_log = plat_switch_int("a9log", 0) > 0;
    PLOG_I("a9l: block at phys %08lx, generation %08lx, flags %lx, a9log %d", (unsigned long)a9l_blk->self_phys,
           (unsigned long)a9l_blk->generation, (unsigned long)a9l_blk->flags, s_log);
}

int plat_a9l_on(void) { return s_on; }

void plat_a9l_beat(unsigned role, uint32_t stage) {
    if (s_on) {
        a9l_heartbeat(role, stage);
    }
}

void plat_a9l_frame(uint32_t frame, uint64_t now) {
    if (!s_on) {
        return;
    }
    a9l_heartbeat(A9L_ROLE_MAIN, 0);
    uint32_t dt = s_last_tick != 0 ? (uint32_t)(now - s_last_tick) : 0u;
    s_last_tick = now;
    a9l_frame_end(frame, &dt, 1);
    uint32_t present = (uint32_t)a9l_present();
    if (present != s_last_present) {
        s_last_present = present;
        PLOG_I("a9l: ARM9 module %s (frame %lu)", present ? "answers" : "gone", (unsigned long)frame);
    }
    if (frame % STATS_FRAMES == 0) {
        A9lStatsClient s;
        a9l_stats(&s);
        u32 tpu = SYSCLOCK_ARM11 / 1000000u; /* ticks per us */
        u32 avg100 = s.frames ? (u32)(s.frame_ticks_sum / s.frames) * 100u / tpu : 0u; /* hundredths of us */
        PLOG_I("a9l: frames %lu, frame_end avg %lu.%02lu us max %lu us, records %lu bytes %lu dropped %lu, log calls %lu avg %lu us, present %lu",
               (unsigned long)s.frames, (unsigned long)(avg100 / 100u), (unsigned long)(avg100 % 100u),
               (unsigned long)(s.frame_ticks_max / tpu), (unsigned long)s.records, (unsigned long)s.bytes,
               (unsigned long)s.dropped, (unsigned long)s.log_calls,
               (unsigned long)(s.log_calls ? (u32)(s.log_ticks_sum / s.log_calls) / tpu : 0u), (unsigned long)s.present);
    }
}

/* HOME or sleep (1) and a held watchdog (2: loads, probes, the paused game thread): either one pauses the ARM9 check. */
void plat_a9l_pause(int reason, int on) {
    if (!s_on) {
        return;
    }
    unsigned was = s_pause_bits;
    if (on) {
        s_pause_bits |= (unsigned)reason;
    } else {
        s_pause_bits &= ~(unsigned)reason;
    }
    if ((was != 0) != (s_pause_bits != 0)) {
        a9l_pause(s_pause_bits != 0);
    }
}

void plat_a9l_exit(void) {
    if (s_on) {
        s_on = 0;
        s_log = 0;
        a9l_exit();
    }
}

int plat_a9l_vlog(int level, const char* fmt, va_list ap) {
    if (!s_log || !a9l_present()) {
        return 0;
    }
    va_list cp;
    va_copy(cp, ap);
    int r = a9l_vlog(level, fmt, cp);
    va_end(cp);
    return r == 0;
}
