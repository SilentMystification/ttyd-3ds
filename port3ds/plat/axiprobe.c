/* Read-only probe of the Luma k11 extension's physical-memory mapping (docs/archive/ARM9_CHANNEL_RESEARCH.md section 4, T 1, 3, 5).
 *
 * Switch axiprobe=1 (dev build, Debug mode only; anything else = nothing here runs). Luma maps physical memory below
 * 0x30000000 at PA|0x80000000, uncached and user accessible. The probe answers from the ARM11 side:
 *  1. Does this process read VA 0x9FF80000 (AXI WRAM PA 0x1FF80000) and VA 0x90163000 (PXI, PA 0x10163000) at all?
 *     Guard: svcQueryMemory must show the whole span mapped and readable, before the first access and again before every
 *     chunk. Not mapped: one "[AXIPROBE] not mapped" line and the probe stops. The probe never writes to either range.
 *  2. Which 32-byte lines of AXI WRAM never change (first snapshot hash per line, rescan in a loop, 4 KB per frame)?
 *     Candidates for a mailbox line. Summary every 10 s, at HOME/sleep changes and at exit.
 *  3. Which values has PXI_SYNC (32-bit at VA 0x90163000) held, and how often (read once per frame)?
 * Switch axibytes=N (256..32768, default 4096): bytes scanned per frame. The reads are strongly ordered and uncached,
 * so the cost per frame is measured and logged in every summary.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <3ds.h>

#include "plat/plat.h"
#include "plat_internal.h"

#define AXI_VA 0x9FF80000u
#define AXI_BYTES 0x80000u
#define LINE 32u
#define LINES (AXI_BYTES / LINE)
#define PXI_VA 0x90163000u
#define PXI_MAX 16
#define TOPN 8
#define SUMMARY_MS 10000u

enum { L_SCANNED = 1, L_CHANGED = 2, L_ZERO = 4 };

static int s_on, s_dead, s_axi_ok, s_pxi_ok;
static u32 s_chunk = 4096;
static u32 s_cursor; /* next line */
static u32 s_passes;
static u32 s_hash[LINES];
static u8 s_flag[LINES];
static u32 s_pxi_val[PXI_MAX], s_pxi_cnt[PXI_MAX], s_pxi_first[PXI_MAX], s_pxi_over, s_pxi_n;
static u64 s_cost_sum, s_cost_max, s_frames;
static u64 s_last_sum_tick;

static int span_readable(u32 va, u32 bytes, const char* what, int log_info) {
    MemInfo mi;
    PageInfo pi;
    Result r = svcQueryMemory(&mi, &pi, va);
    if (log_info) {
        PLOG_I("[AXIPROBE] query %s va %08lx: result %08lx base %08lx size %08lx perm %lx state %lx", what,
               (unsigned long)va, (unsigned long)r, R_SUCCEEDED(r) ? (unsigned long)mi.base_addr : 0ul,
               R_SUCCEEDED(r) ? (unsigned long)mi.size : 0ul, R_SUCCEEDED(r) ? (unsigned long)mi.perm : 0ul,
               R_SUCCEEDED(r) ? (unsigned long)mi.state : 0ul);
    }
    return R_SUCCEEDED(r) && mi.base_addr <= va && mi.base_addr + mi.size >= va + bytes && (mi.perm & MEMPERM_READ) != 0 &&
           mi.state != MEMSTATE_FREE;
}

void plat_axi_init(void) {
    if (PLAT_RETAIL_BUILD || !plat_is_dev_build() || !plat_debug() || plat_switch_int("axiprobe", 0) <= 0) {
        return;
    }
    int n = plat_switch_int("axibytes", 4096);
    s_chunk = (u32)(n < 256 ? 256 : n > 32768 ? 32768 : n) & ~(LINE - 1u);
    s_axi_ok = span_readable(AXI_VA, AXI_BYTES, "axi", 1);
    s_pxi_ok = span_readable(PXI_VA, 4, "pxi", 1);
    if (!s_axi_ok && !s_pxi_ok) {
        PLOG_I("[AXIPROBE] not mapped (axi %08lx, pxi %08lx): probe stopped, the game runs on", (unsigned long)AXI_VA,
               (unsigned long)PXI_VA);
        s_dead = 1;
        return;
    }
    PLOG_I("[AXIPROBE] on: axi %s, pxi %s, %lu bytes per frame, %lu lines", s_axi_ok ? "mapped" : "not mapped",
           s_pxi_ok ? "mapped" : "not mapped", (unsigned long)s_chunk, (unsigned long)LINES);
    s_on = 1;
    s_last_sum_tick = svcGetSystemTick();
}

static void pxi_sample(u32 frame) {
    u32 v = *(volatile const u32*)PXI_VA;
    for (u32 i = 0; i < s_pxi_n; i++) {
        if (s_pxi_val[i] == v) {
            s_pxi_cnt[i]++;
            return;
        }
    }
    if (s_pxi_n < PXI_MAX) {
        s_pxi_val[s_pxi_n] = v;
        s_pxi_cnt[s_pxi_n] = 1;
        s_pxi_first[s_pxi_n] = frame;
        s_pxi_n++;
        PLOG_I("[AXIPROBE] pxi_sync new value %08lx at frame %lu (distinct %lu)", (unsigned long)v, (unsigned long)frame,
               (unsigned long)s_pxi_n);
    } else {
        s_pxi_over++;
    }
}

static void axi_scan(void) {
    u32 lines = s_chunk / LINE;
    if (s_cursor + lines > LINES) {
        lines = LINES - s_cursor;
    }
    if (!span_readable(AXI_VA + s_cursor * LINE, lines * LINE, "axi chunk", 0)) {
        PLOG_W("[AXIPROBE] axi chunk at %08lx no longer readable: scan stopped", (unsigned long)(AXI_VA + s_cursor * LINE));
        s_axi_ok = 0;
        return;
    }
    for (u32 i = 0; i < lines; i++) {
        u32 ln = s_cursor;
        const volatile u32* p = (const volatile u32*)(AXI_VA + ln * LINE);
        u32 h = 0x811C9DC5u, any = 0;
        for (int k = 0; k < 8; k++) {
            u32 w = p[k];
            any |= w;
            h = (h ^ w) * 0x01000193u;
        }
        u8 f = s_flag[ln];
        if (!(f & L_SCANNED)) {
            s_hash[ln] = h;
            s_flag[ln] = (u8)(L_SCANNED | (any == 0 ? L_ZERO : 0));
        } else if (s_hash[ln] != h) {
            s_flag[ln] = (u8)(f | L_CHANGED);
        }
        if (++s_cursor >= LINES) {
            s_cursor = 0;
            s_passes++;
        }
    }
}

typedef struct {
    u32 start, len, zero;
} Run;

static void summary(const char* tag) {
    u32 scanned = 0, constant = 0, zero_const = 0, longest = 0, run = 0, runzero = 0, runstart = 0;
    Run top[TOPN];
    u32 ntop = 0;
    memset(top, 0, sizeof(top));
    for (u32 i = 0; i <= LINES; i++) {
        u8 f = i < LINES ? s_flag[i] : 0;
        int cst = (f & L_SCANNED) && !(f & L_CHANGED);
        u32 z = (f & L_ZERO) != 0;
        if (i < LINES) {
            scanned += (f & L_SCANNED) != 0;
            constant += (u32)cst;
            zero_const += (u32)(cst && z);
        }
        if (cst && run != 0 && z == runzero) {
            run++;
            continue;
        }
        if (run != 0) {
            if (run > longest) {
                longest = run;
            }
            u32 pos = ntop;
            while (pos > 0 && top[pos - 1].len < run) {
                pos--;
            }
            if (pos < TOPN) {
                u32 last = ntop < TOPN ? ntop : TOPN - 1;
                for (u32 j = last; j > pos; j--) {
                    top[j] = top[j - 1];
                }
                top[pos].start = runstart;
                top[pos].len = run;
                top[pos].zero = runzero;
                if (ntop < TOPN) {
                    ntop++;
                }
            }
        }
        run = cst ? 1 : 0;
        runstart = i;
        runzero = z;
    }
    u32 tpu = SYSCLOCK_ARM11 / 1000000u;
    u32 avg100 = s_frames ? (u32)(s_cost_sum / s_frames) * 100u / tpu : 0u;
    PLOG_I("[AXIPROBE] %s: passes %lu scanned %lu/%lu constant %lu (zero %lu) longest run %lu lines (%lu bytes); cost/frame avg %lu.%02lu us max %lu us over %lu frames (%lu B/frame)",
           tag, (unsigned long)s_passes, (unsigned long)scanned, (unsigned long)LINES, (unsigned long)constant,
           (unsigned long)zero_const, (unsigned long)longest, (unsigned long)(longest * LINE), (unsigned long)(avg100 / 100u),
           (unsigned long)(avg100 % 100u), (unsigned long)(s_cost_max / tpu), (unsigned long)s_frames, (unsigned long)s_chunk);
    for (u32 i = 0; i < ntop; i += 4) {
        char buf[200];
        int n = 0;
        for (u32 j = i; j < ntop && j < i + 4; j++) {
            n += snprintf(buf + n, sizeof(buf) - (size_t)n, " %08lx+%lx%s", (unsigned long)(0x1FF80000u + top[j].start * LINE),
                          (unsigned long)(top[j].len * LINE), top[j].zero ? "z" : "");
        }
        PLOG_I("[AXIPROBE] %s top constant ranges (pa+bytes, z = all zero):%s", tag, buf);
    }
    char pb[260];
    int n = 0;
    for (u32 i = 0; i < s_pxi_n; i++) {
        n += snprintf(pb + n, sizeof(pb) - (size_t)n, " %08lx x%lu@%lu", (unsigned long)s_pxi_val[i], (unsigned long)s_pxi_cnt[i],
                      (unsigned long)s_pxi_first[i]);
    }
    PLOG_I("[AXIPROBE] %s pxi_sync %s distinct %lu (over %lu):%s", tag, s_pxi_ok ? "read" : "not mapped", (unsigned long)s_pxi_n,
           (unsigned long)s_pxi_over, n ? pb : " none");
}

void plat_axi_frame(uint32_t frame, uint64_t now) {
    if (!s_on || s_dead) {
        return;
    }
    u64 t0 = svcGetSystemTick();
    if (s_pxi_ok) {
        pxi_sample(frame);
    }
    if (s_axi_ok) {
        axi_scan();
    }
    u64 c = svcGetSystemTick() - t0;
    s_cost_sum += c;
    if (c > s_cost_max) {
        s_cost_max = c;
    }
    s_frames++;
    if (now - s_last_sum_tick >= (u64)SUMMARY_MS * (SYSCLOCK_ARM11 / 1000u)) {
        s_last_sum_tick = now;
        summary("periodic");
    }
}

/* HOME or sleep begins (on) or ends (off): gpuown's APT hook. */
void plat_axi_pause(int on) {
    if (!s_on || s_dead) {
        return;
    }
    if (s_pxi_ok) {
        pxi_sample(0xFFFFFFFFu); /* one extra sample at the transition (frame field 4294967295) */
    }
    summary(on ? "home/sleep begin" : "home/sleep end");
}

void plat_axi_exit(void) {
    if (s_on && !s_dead) {
        summary("exit");
        s_on = 0;
    }
}
