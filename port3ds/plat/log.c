/* Non-blocking log for the TTYD 3DS port.
 *
 * Ported from the Paper Mario 3DS port (3ds/src/pm_log.c), keeping what the
 * hardware runs there taught:
 *   - Producers (game, render, audio threads) only format a line and copy it
 *     into a slot of a lock-free queue. They make no SD, socket or console
 *     call. A full queue drops the new line and counts it.
 *   - One writer thread at the lowest priority on core 1 writes latest.log,
 *     the replay ring, the live socket and the bottom console, and fsyncs
 *     about once a second. Before it runs, lines are written directly.
 *   - The console is skipped for a batch when more than 128 lines wait (it
 *     is the slowest output and latest.log has every line).
 *   - Crash path: the queue is written in the crashing thread, the drain lock
 *     is kept so the writer never runs again, later lines go direct.
 * Every line starts with #<sequence>; a gap means lost lines.
 *
 * Sinks (docs/PORT_3DS_DEBUG_COST.md, "Log sinks"):
 *   - the RAM log buffer (128 KB ring, a monotonic byte count since boot): always, in Debug mode. It is the backlog for
 *     a live-log client that connects later, the file the PC reads over devupdate when latest.log is not on the card
 *     (plat_log_virtual_read), and the context kept at a crash;
 *   - the live log socket, when a client is connected;
 *   - latest.log on the card: OFF unless the switch logsd=1 or the Debug option "Log to SD card" is on. The log
 *     writer then writes one batch per wake and fsyncs every few seconds;
 *   - crash path, always: crash.txt (the crash library), plus crashlog.txt (the last 64 KB of the RAM buffer and the
 *     crash lines) when latest.log is not being written.
 *
 * The producers do not format: plat_vlog copies the raw arguments (logfmt.c, %s strings by value) and the writer
 * thread renders the text. A format that cannot be replayed, or one that is not a string literal, is formatted at
 * call time as before.
 */
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "logfmt.h"
#include "plat/options.h"
#include "plat_internal.h"

#define LIVE_PORT 17492
#define RING_BYTES 32768 /* the early buffer (static): the lines before plat_log_init allocates the big one */
#define LOGBUF_BYTES (128u * 1024u) /* the RAM log buffer; a power of two */
#define REPLAY_BYTES 32768 /* what a live-log client gets on connect */
#define CRASH_TAIL_BYTES (64u * 1024u)
#define SD_SYNC_SECONDS 3
#define SLOTS 1024
#define SLOT_TEXT 256
#define SOC_BUFFER_BYTES 0x100000
#define LIVE_STALL_TICKS (3ull * PLAT_TICKS_PER_SEC)

/* kind 0: text holds the finished line ("#seq text\n"), len its length. kind 1 (deferred): fmt and the raw
 * arguments (len bytes in text) wait for the writer, seq is the line's number. */
typedef struct {
    u32 state; /* 0 free, 1 committed */
    u32 seq;
    const char* fmt;
    u16 len;
    u8 kind;
    u8 has_float; /* the arguments hold a double: not rendered at a crash (float printing can allocate) */
    char text[SLOT_TEXT];
} Slot;

static Slot* s_slots; /* placed with PLAT_PLACE_LOG once memplace is up */
static u32 s_head, s_tail, s_seq;
static u32 s_dropped, s_drop_total;
static int s_level = PLAT_LOG_INFO; /* the chosen level (loglevel=, the Select menu) */
static int s_max = PLAT_LOG_INFO;   /* the level in force: -1 in retail mode, nothing is formatted */
static int s_off;                   /* booted in retail mode without retailkeep=log: no file, queue or writer */
static int s_log_fd = -1;
static int s_logsd;     /* latest.log is written on the card (logsd=1 or the Debug option) */
static int s_ready;     /* the big RAM buffer exists: Debug mode, plat_log_init finished */
static int s_crashlog_fd = -1;
static int s_writer_on, s_writer_stop, s_crashed, s_dirty;
static int s_quiesce;          /* exit E8 on: plat_vlog does no I/O on any thread (RAM ring only) */
static u32 s_quiesce_dropped;  /* lines dropped in quiesce mode (no ring) */
static int s_io_suspect;       /* the hang watch found the writer stuck: the crash path does no card or socket I/O */
static int s_test_stall;       /* hangtest=log: the writer thread stops draining (a stand-in for a stuck write) */
static Thread s_writer;
static LightLock s_drain_lock, s_console_lock;
static LightEvent s_wake, s_flushed;

/* The log buffer: s_lb points at s_ring until plat_log_init allocates the big one. s_lb_pos counts the bytes since boot
 * (the byte at monotonic offset x lives at s_lb[x & (size - 1)]). One writer appends (the log writer thread; direct
 * writes before it and after a crash); the devupdate server and the crash path only read. */
static char s_ring[RING_BYTES];
static char* s_lb = s_ring;
static u32 s_lb_size = RING_BYTES;
static u32 s_lb_pos;
static int s_listen_fd = -1, s_client = -1, s_soc_up;
static u32* s_soc_buffer;
static u64 s_live_ok_tick;

/* Cost counters of the debug pipeline (plat_log_cost_take; on only with gxthreadstats or the switch dbgcost, Debug mode).
 * Producers add the ticks spent inside plat_vlog (formatting and the queue copy: the game and render thread's cost),
 * the writer adds its own busy ticks and its calls. All racy-free: relaxed atomics, read once per window. */
static int s_cost_on;
static u64 s_c_fmt_ticks, s_c_writer_ticks, s_c_est_ticks;
static u32 s_c_deferred, s_c_fallback, s_fb_logged;
static u32 s_c_lines, s_c_bytes, s_c_wakes, s_c_sends, s_c_sent_bytes, s_c_writes, s_c_accepts;
/* Where the writer's busy time goes (the wall time of one wake is mostly waiting, not CPU: accept is a soc IPC call that
 * queues behind the update server's poll on the same soc session): the accept calls' ticks and the longest one, the drain's
 * ticks. And the core 1 probe (switch c1probe=1): a thread of the writer's own priority that only reads the tick counter;
 * what it did not get is time that higher-priority threads (ours, the system's) used on core 1 (or the app's CPU limit). */
static u64 s_c_accept_ticks, s_c_accept_max, s_c_drain_ticks;
static u64 s_c1_run_ticks, s_c1_gap_ticks, s_c1_gap_max;
static int s_c1_probe_on;

static char s_console_pending[4096];
static unsigned s_console_pending_n;
static int s_console_up;

void plat_console_lock(void) { LightLock_Lock(&s_console_lock); }
int plat_console_trylock(void) { return LightLock_TryLock(&s_console_lock) == 0; }
void plat_console_unlock(void) { LightLock_Unlock(&s_console_lock); }
int plat_log_level(void) { return s_level; }
void plat_log_set_level(int level) {
    s_level = level < 0 ? 0 : level > 3 ? 3 : level;
    if (!plat_retail()) {
        s_max = s_level;
    }
}
void plat_log_retail_now(int on) { s_max = on || s_off ? -1 : s_level; }
static void (*s_line_hook)(const char* line);
void plat_log_set_line_hook(void (*fn)(const char* line)) { s_line_hook = fn; }
unsigned plat_log_dropped(void) { return s_drop_total + s_dropped; }

static void ring_add(const char* src, int n) {
    u32 pos = s_lb_pos, mask = s_lb_size - 1;
    for (int i = 0; i < n; i++) {
        s_lb[(pos + (u32)i) & mask] = src[i];
    }
    __atomic_store_n(&s_lb_pos, pos + (u32)n, __ATOMIC_RELEASE);
}

/* The newest REPLAY_BYTES (or what the buffer still holds) to a socket, after the offset line. */
static void ring_replay(int fd) {
    u32 pos = s_lb_pos, mask = s_lb_size - 1;
    u32 have = pos < s_lb_size ? pos : s_lb_size;
    u32 take = have < REPLAY_BYTES ? have : REPLAY_BYTES;
    /* One line first (not part of the log): the byte offset of what follows, so a PC reader can join the stream to
     * the bytes it read over devupdate (the live stream and the RAM log have the same bytes at the same offsets). */
    char hello[48];
    int hn = snprintf(hello, sizeof(hello), "@@ livelog offset %lu\n", (unsigned long)(pos - take));
    if (send(fd, hello, (size_t)hn, 0) < 0) {
        return;
    }
    for (u32 off = pos - take; off != pos;) {
        u32 idx = off & mask;
        u32 chunk = s_lb_size - idx;
        if (chunk > pos - off) {
            chunk = pos - off;
        }
        if (send(fd, s_lb + idx, chunk, 0) < 0) {
            return;
        }
        off += chunk;
    }
}

/* The RAM log as a file for the devupdate server ("files get @/latest.log OFFSET"): bytes from monotonic offset
 * off, *total = bytes since boot. Used while latest.log is not on the card; (size_t)-1 means "read the real file".
 * Bytes that the ring no longer holds are answered as one note of the same length ("[log: N bytes lost]", spaces,
 * newline), so the offsets the PC keeps stay right. */
size_t plat_log_virtual_read(const char* rel, uint64_t off, void* out, size_t cap, uint64_t* total, void* user) {
    (void)user;
    if (!s_ready || s_logsd || strcmp(rel, "latest.log") != 0) {
        return (size_t)-1;
    }
    /* The writer is the lowest priority thread of core 1: a game that keeps that core busy (the gameprof runs on some
     * maps) leaves it no time for seconds, and the ring stays empty while the game runs on (the PC saw a 0 byte
     * latest.log and "no new boot line" for 60 s). The server thread, which has the higher priority, drains the queue
     * into the ring itself first. */
    plat_log_flush_now();
    char* o = out;
    u32 size = s_lb_size, mask = size - 1;
    u32 pos = __atomic_load_n(&s_lb_pos, __ATOMIC_ACQUIRE);
    *total = pos;
    if (off >= pos || cap == 0) {
        return 0;
    }
    u32 oldest = pos > size ? pos - size : 0;
    if (oldest > 0) { /* start at a line: skip the cut one */
        u32 k = oldest;
        while (k < pos && k - oldest < 512 && s_lb[k & mask] != '\n') {
            k++;
        }
        oldest = k < pos && s_lb[k & mask] == '\n' ? k + 1 : oldest;
    }
    size_t n = 0;
    u32 at = (u32)off;
    if (at < oldest) {
        u32 lost = oldest - at;
        char note[40];
        int t = snprintf(note, sizeof(note), "[log: %lu bytes lost]", (unsigned long)lost);
        size_t fill = lost < cap ? lost : cap;
        for (size_t i = 0; i < fill; i++) {
            o[i] = (int)i < t && lost > (u32)t ? note[i] : ' ';
        }
        if (fill > 0) {
            /* Always end the chunk with a newline, also when the lost part is longer than cap: a PC reader that keeps
             * only whole lines would otherwise never get past a long lost run (the log looks stuck). */
            o[fill - 1] = '\n';
        }
        n = fill;
        at += (u32)fill;
    }
    u32 want = pos - at;
    if (want > cap - n) {
        want = (u32)(cap - n);
    }
    for (u32 i = 0; i < want; i++) {
        o[n + i] = s_lb[(at + i) & mask];
    }
    u32 pos2 = __atomic_load_n(&s_lb_pos, __ATOMIC_ACQUIRE);
    u32 keep = pos2 > size ? pos2 - size : 0; /* the writer went on: the oldest copied bytes may be overwritten */
    for (u32 i = 0; i < want && at + i < keep; i++) {
        o[n + i] = ' ';
    }
    *total = pos2;
    return n + want;
}

static void accept_client(void) {
    if (s_listen_fd < 0) {
        return;
    }
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    int fd = accept(s_listen_fd, (struct sockaddr*)&addr, &len);
    if (fd < 0) {
        return;
    }
    fcntl(fd, F_SETFL, O_NONBLOCK);
    if (s_client >= 0) {
        close(s_client);
    }
    s_client = fd;
    s_live_ok_tick = 0;
    ring_replay(fd);
}

void plat_log_poll(void) {
    if (!__atomic_load_n(&s_writer_on, __ATOMIC_ACQUIRE)) {
        accept_client();
    }
}

static void console_write(const char* body, size_t n) {
    if (!s_console_up) {
        if (s_console_pending_n + n < sizeof(s_console_pending)) {
            memcpy(s_console_pending + s_console_pending_n, body, n);
            s_console_pending_n += (unsigned)n;
        }
        return;
    }
    plat_console_log(body, n);
}

void plat_log_console_ready(void) {
    plat_console_lock();
    s_console_up = 1;
    if (s_off) {
        s_console_pending_n = 0; /* retail: no log on the screen, not even the boot lines */
    }
    if (s_console_pending_n) {
        plat_console_log(s_console_pending, s_console_pending_n);
        s_console_pending_n = 0;
    }
    plat_console_unlock();
}

void plat_log_init(int live) {
    LightLock_Init(&s_console_lock);
    LightLock_Init(&s_drain_lock);
    LightEvent_Init(&s_wake, RESET_ONESHOT);
    LightEvent_Init(&s_flushed, RESET_ONESHOT);

    /* Keep the previous run: a crash trace must survive the next boot. A start that writes latest.log (logsd) moves
     * the old one to previous.log (replacing it) and starts a new one. */
    int sd_flag = plat_switch_int("logsd", -1);
    s_logsd = !plat_retail() && (sd_flag >= 0 ? sd_flag != 0 : plat_opt_get(PLAT_OPT_KEY_LOGSD, 0) != 0);
    struct stat lst;
    if (s_logsd || stat("latest.log", &lst) == 0) { /* without logsd an old latest.log still becomes previous.log */
        unlink("previous.log");
        rename("latest.log", "previous.log");
    }
    if (plat_retail() && (PLAT_RETAIL_BUILD || !plat_retail_keeps("log"))) {
        /* Retail mode: no latest.log, no live log, no writer thread; plat_vlog returns at its first compare.
         * The lines kept before this point (the options file read) are dropped. retailkeep=log keeps the log
         * (identity checks with gwdump); the TTYD_RETAIL build has no log to keep. */
        s_off = 1;
        s_max = -1;
        s_lb_pos = 0;
        s_console_pending_n = 0;
        return;
    }
    if (s_logsd) {
        s_log_fd = open("latest.log", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    }
    /* The RAM log buffer, from the normal heap (not QTM): the early lines move over, the newest bytes kept. */
    char* big = malloc(LOGBUF_BYTES);
    if (big != NULL) {
        u32 keep = s_lb_pos < RING_BYTES ? s_lb_pos : RING_BYTES;
        for (u32 x = s_lb_pos - keep; x != s_lb_pos; x++) {
            big[x & (LOGBUF_BYTES - 1)] = s_lb[x & (RING_BYTES - 1)];
        }
        s_lb = big;
        s_lb_size = LOGBUF_BYTES;
    }
    s_ready = 1;

    char lv[16];
    if (plat_switch_value("loglevel", lv, sizeof(lv))) {
        s_level = lv[0] >= '0' && lv[0] <= '3' ? lv[0] - '0'
                : lv[0] == 'e' ? PLAT_LOG_ERROR
                : lv[0] == 'w' ? PLAT_LOG_WARN
                : lv[0] == 'd' ? PLAT_LOG_DEBUG
                : PLAT_LOG_INFO;
    }
    s_max = s_level;

    if (!live) {
        return;
    }
    /* socInit needs a page-aligned heap buffer (not linear memory). */
    s_soc_buffer = memalign(0x1000, SOC_BUFFER_BYTES);
    Result rc = s_soc_buffer ? socInit(s_soc_buffer, SOC_BUFFER_BYTES) : -1;
    if (R_FAILED(rc)) {
        PLOG_W("live log: off (socInit %08lx)", (unsigned long)rc);
        free(s_soc_buffer);
        s_soc_buffer = NULL;
        return;
    }
    s_soc_up = 1;
    s_listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (s_listen_fd < 0) {
        PLOG_E("live log: socket failed errno %d", errno);
        return;
    }
    int yes = 1;
    setsockopt(s_listen_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(LIVE_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s_listen_fd, (struct sockaddr*)&addr, sizeof(addr)) < 0 || listen(s_listen_fd, 1) < 0) {
        PLOG_E("live log: bind/listen on %d failed errno %d", LIVE_PORT, errno);
        close(s_listen_fd);
        s_listen_fd = -1;
        return;
    }
    fcntl(s_listen_fd, F_SETFL, O_NONBLOCK);
    PLOG_W("live log: port %d", LIVE_PORT);
}

/* Before the writer: write the line now (boot lines, and every line after a
 * crash). */
static void direct_write(const char* line, int n, const char* body, size_t bl) {
    if (s_line_hook != NULL) {
        s_line_hook(body);
    }
    if (s_log_fd >= 0 && write(s_log_fd, line, (size_t)n) > 0) {
        fsync(s_log_fd);
    }
    ring_add(line, n);
    if (s_client >= 0 && send(s_client, line, (size_t)n, 0) != n) { /* error or a part sent: the stream must not skip bytes */
        close(s_client);
        s_client = -1;
    }
    if (plat_console_trylock()) {
        console_write(body, bl);
        plat_console_unlock();
    }
}

/* The deferred path keeps only the format's address: it must be in the program image (a literal), not on a stack or
 * heap that is gone when the writer runs. The linker script gives the image's ends. */
extern char __start__[], __bss_start__[];
static inline int fmt_is_static(const char* f) { return f >= __start__ && f < __bss_start__; }

/* The text of a line is in t after pre prefix characters and r characters of message (r as vsnprintf returned it):
 * cut to the slot, end with a newline, NUL after it. Returns the length. */
static int finish_text(char* t, int pre, int r) {
    int n = r < 0 ? pre : pre + r;
    if (n >= SLOT_TEXT) {
        n = SLOT_TEXT - 1; /* cut: the last character becomes the newline */
        t[n - 1] = '\n';
    } else if (n == pre || t[n - 1] != '\n') {
        if (n < SLOT_TEXT - 1) {
            t[n++] = '\n';
        } else {
            t[n - 1] = '\n';
        }
    }
    t[n] = '\0';
    return n;
}

void plat_vlog(int level, const char* fmt, va_list ap) {
    if (PLAT_RETAIL_BUILD || level > s_max) {
        return;
    }
    if (plat_a9l_vlog(level, fmt, ap)) {
        return; /* a binary record for the ARM9 (switch a9log=1 and an ARM9 module answers): no formatting here */
    }
    int on = __atomic_load_n(&s_writer_on, __ATOMIC_ACQUIRE);
    if (on && __atomic_load_n(&s_head, __ATOMIC_RELAXED) - __atomic_load_n(&s_tail, __ATOMIC_ACQUIRE) >= SLOTS) {
        __atomic_fetch_add(&s_dropped, 1, __ATOMIC_RELAXED);
        return;
    }
    u64 t0 = s_cost_on ? svcGetSystemTick() : 0;
    if (!on && __atomic_load_n(&s_quiesce, __ATOMIC_ACQUIRE)) {
        /* Exit quiesce: no file write, no socket send, no console, no hook. RAM ring only (position reserved
         * atomically: several exit threads log at once), else the line is dropped and counted. */
        if (s_lb == NULL) {
            __atomic_fetch_add(&s_quiesce_dropped, 1, __ATOMIC_RELAXED);
            return;
        }
        char qb[SLOT_TEXT + 16];
        int qp = snprintf(qb, sizeof(qb), "#%lu ", (unsigned long)__atomic_fetch_add(&s_seq, 1, __ATOMIC_RELAXED));
        if (qp < 0 || qp >= (int)sizeof(qb) - 2) {
            return;
        }
        int qr = vsnprintf(qb + qp, SLOT_TEXT, fmt, ap);
        int qn = qr < 0 ? qp : qp + (qr < SLOT_TEXT ? qr : SLOT_TEXT - 1);
        if (qn == qp || qb[qn - 1] != '\n') {
            qb[qn++] = '\n';
        }
        u32 mask = s_lb_size - 1;
        u32 pos = __atomic_fetch_add(&s_lb_pos, (u32)qn, __ATOMIC_ACQ_REL);
        for (int i = 0; i < qn; i++) {
            s_lb[(pos + (u32)i) & mask] = qb[i];
        }
        return;
    }
    if (!on) {
        char body[SLOT_TEXT];
        vsnprintf(body, sizeof(body), fmt, ap);
        size_t bl = strlen(body);
        if ((bl == 0 || body[bl - 1] != '\n') && bl + 1 < sizeof(body)) {
            body[bl++] = '\n';
            body[bl] = '\0';
        }
        char line[SLOT_TEXT + 16];
        int n = snprintf(line, sizeof(line), "#%lu %s", (unsigned long)__atomic_fetch_add(&s_seq, 1, __ATOMIC_RELAXED), body);
        if (n > 0) {
            direct_write(line, n < (int)sizeof(line) ? n : (int)sizeof(line) - 1, body, bl);
        }
        return;
    }
    u32 h = __atomic_load_n(&s_head, __ATOMIC_RELAXED);
    for (;;) {
        if (h - __atomic_load_n(&s_tail, __ATOMIC_ACQUIRE) >= SLOTS) {
            __atomic_fetch_add(&s_dropped, 1, __ATOMIC_RELAXED);
            return;
        }
        if (__atomic_compare_exchange_n(&s_head, &h, h + 1, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            break;
        }
    }
    Slot* sl = &s_slots[h % SLOTS];
    u32 seq = __atomic_fetch_add(&s_seq, 1, __ATOMIC_RELAXED);
    int n = 0, deferred = 0, has_float = 0;
    if (fmt_is_static(fmt)) {
        /* The cheap path: copy the raw arguments, the writer thread formats them. */
        va_list cp;
        va_copy(cp, ap);
        int an = logfmt_capture(fmt, cp, (unsigned char*)sl->text, SLOT_TEXT, &has_float);
        va_end(cp);
        if (an >= 0) {
            sl->fmt = fmt;
            sl->seq = seq;
            sl->len = (u16)an;
            sl->kind = 1;
            sl->has_float = (u8)has_float;
            n = an;
            deferred = 1;
        }
    }
    if (!deferred) {
        /* Format straight into the slot (the sequence prefix, then the message): one pass, no stack copy. */
        int pre = snprintf(sl->text, SLOT_TEXT, "#%lu ", (unsigned long)seq);
        if (pre < 0 || pre >= SLOT_TEXT) {
            pre = 0;
        }
        int r = vsnprintf(sl->text + pre, (size_t)(SLOT_TEXT - pre), fmt, ap);
        n = finish_text(sl->text, pre, r);
        sl->len = (u16)n;
        sl->kind = 0;
    }
    __atomic_store_n(&sl->state, 1, __ATOMIC_RELEASE);
    u32 t = __atomic_load_n(&s_tail, __ATOMIC_RELAXED);
    if (h == t || h - t == SLOTS / 8) {
        LightEvent_Signal(&s_wake);
    }
    if (s_cost_on) {
        u64 t1 = svcGetSystemTick();
        __atomic_fetch_add(&s_c_fmt_ticks, t1 - t0, __ATOMIC_RELAXED);
        __atomic_fetch_add(&s_c_lines, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&s_c_bytes, (u32)n, __ATOMIC_RELAXED);
        __atomic_fetch_add(deferred ? &s_c_deferred : &s_c_fallback, 1, __ATOMIC_RELAXED);
        if (deferred && (seq & 7) == 0) {
            /* What the same line would cost formatted here (every 8th line, scaled): the "before" figure of the cost
             * line. The scratch text is thrown away. */
            char scratch[SLOT_TEXT];
            vsnprintf(scratch, sizeof(scratch), fmt, ap);
            __atomic_fetch_add(&s_c_est_ticks, (svcGetSystemTick() - t1) * 8, __ATOMIC_RELAXED);
        } else if (!deferred) {
            __atomic_fetch_add(&s_c_est_ticks, t1 - t0, __ATOMIC_RELAXED);
        }
    }
    if (!deferred && !__atomic_exchange_n(&s_fb_logged, 1, __ATOMIC_RELAXED)) {
        plat_log(PLAT_LOG_WARN, "log: format not deferred, done at call time (shown once): %s", fmt);
    }
}

/* One window of the pipeline's own cost (Debug mode, gxthreadstats or dbgcost): reads and clears. Times in us. */
int plat_log_cost_take(PlatLogCost* c) {
    if (!s_cost_on) {
        return 0;
    }
    const u32 us = SYSCLOCK_ARM11 / 1000000u;
    c->lines = __atomic_exchange_n(&s_c_lines, 0, __ATOMIC_RELAXED);
    c->bytes = __atomic_exchange_n(&s_c_bytes, 0, __ATOMIC_RELAXED);
    c->format_us = (u32)(__atomic_exchange_n(&s_c_fmt_ticks, 0, __ATOMIC_RELAXED) / us);
    c->writer_wakes = __atomic_exchange_n(&s_c_wakes, 0, __ATOMIC_RELAXED);
    c->writer_us = (u32)(__atomic_exchange_n(&s_c_writer_ticks, 0, __ATOMIC_RELAXED) / us);
    c->sends = __atomic_exchange_n(&s_c_sends, 0, __ATOMIC_RELAXED);
    c->sent_bytes = __atomic_exchange_n(&s_c_sent_bytes, 0, __ATOMIC_RELAXED);
    c->sd_writes = __atomic_exchange_n(&s_c_writes, 0, __ATOMIC_RELAXED);
    c->accepts = __atomic_exchange_n(&s_c_accepts, 0, __ATOMIC_RELAXED);
    c->call_time_us = (u32)(__atomic_exchange_n(&s_c_est_ticks, 0, __ATOMIC_RELAXED) / us);
    c->deferred = __atomic_exchange_n(&s_c_deferred, 0, __ATOMIC_RELAXED);
    c->call_time_lines = __atomic_exchange_n(&s_c_fallback, 0, __ATOMIC_RELAXED);
    c->accept_us = (u32)(__atomic_exchange_n(&s_c_accept_ticks, 0, __ATOMIC_RELAXED) / us);
    c->accept_max_us = (u32)(__atomic_exchange_n(&s_c_accept_max, 0, __ATOMIC_RELAXED) / us);
    c->drain_us = (u32)(__atomic_exchange_n(&s_c_drain_ticks, 0, __ATOMIC_RELAXED) / us);
    c->probe_on = (u32)s_c1_probe_on;
    c->probe_run_us = (u32)(__atomic_exchange_n(&s_c1_run_ticks, 0, __ATOMIC_RELAXED) / us);
    c->probe_gap_us = (u32)(__atomic_exchange_n(&s_c1_gap_ticks, 0, __ATOMIC_RELAXED) / us);
    c->probe_gap_max_us = (u32)(__atomic_exchange_n(&s_c1_gap_max, 0, __ATOMIC_RELAXED) / us);
    return 1;
}

void plat_log(int level, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    plat_vlog(level, fmt, ap);
    va_end(ap);
}

static void out_batch(const char* lines, int n, const char* bodies, int bn) {
    if (n <= 0) {
        return;
    }
    if (s_log_fd >= 0 && write(s_log_fd, lines, (size_t)n) > 0) {
        s_dirty = 1;
        s_c_writes++;
    }
    ring_add(lines, n);
    if (s_client >= 0) {
        int r = send(s_client, lines, (size_t)n, 0);
        s_c_sends++;
        if (r > 0) {
            s_c_sent_bytes += (u32)r;
        }
        if (r > 0 && r < n) {
            /* A part of the batch went out, the rest did not: the stream would skip bytes and the PC joins the stream
             * to the RAM log by byte offset. Close: the PC reconnects and reads the gap from the RAM log. */
            close(s_client);
            s_client = -1;
            s_live_ok_tick = 0;
        } else if (r >= 0) {
            s_live_ok_tick = 0;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
            close(s_client);
            s_client = -1;
        } else {
            /* A reader that stopped: close after 3 s of only EAGAIN; the
             * PC script reconnects and the ring replay fills the gap. */
            u64 now = svcGetSystemTick();
            if (!s_live_ok_tick) {
                s_live_ok_tick = now;
            } else if (now - s_live_ok_tick > LIVE_STALL_TICKS) {
                close(s_client);
                s_client = -1;
                s_live_ok_tick = 0;
            }
        }
    }
    if (__atomic_load_n(&s_head, __ATOMIC_RELAXED) - __atomic_load_n(&s_tail, __ATOMIC_RELAXED) > 128) {
        return;
    }
    /* After a crash the console lock may belong to the dead thread. */
    if (__atomic_load_n(&s_crashed, __ATOMIC_ACQUIRE) ? plat_console_trylock() : (plat_console_lock(), 1)) {
        console_write(bodies, (size_t)bn);
        plat_console_unlock();
    }
}

static void report_drops(void) {
    u32 d = __atomic_exchange_n(&s_dropped, 0, __ATOMIC_RELAXED);
    if (!d) {
        return;
    }
    s_drop_total += d;
    char m[80];
    int n = snprintf(m, sizeof(m), "#%lu log: %lu lines dropped (queue full)\n",
                     (unsigned long)__atomic_fetch_add(&s_seq, 1, __ATOMIC_RELAXED), (unsigned long)d);
    out_batch(m, n, m, n);
}

/* The caller holds s_drain_lock. Slots of the deferred kind are turned into text here (the writer thread, or the
 * crashing thread at a crash: then a line with a float argument is left unformatted, as the printing can allocate). */
static void drain_locked(void) {
    static char lb[8192], bb[8192];
    char tx[SLOT_TEXT];
    int ln = 0, bn = 0;
    u32 t = s_tail;
    int crashed = __atomic_load_n(&s_crashed, __ATOMIC_ACQUIRE);
    for (;;) {
        Slot* sl = &s_slots[t % SLOTS];
        if (__atomic_load_n(&sl->state, __ATOMIC_ACQUIRE) != 1) {
            break;
        }
        const char* text = sl->text;
        int n = sl->len;
        if (sl->kind == 1) {
            int pre = snprintf(tx, sizeof(tx), "#%lu ", (unsigned long)sl->seq);
            if (pre < 0 || pre >= SLOT_TEXT) {
                pre = 0;
            }
            int r;
            if (crashed && sl->has_float) {
                r = snprintf(tx + pre, (size_t)(SLOT_TEXT - pre), "(not formatted at the crash) %s", sl->fmt);
            } else {
                r = logfmt_render(sl->fmt, (const unsigned char*)sl->text, sl->len, tx + pre, SLOT_TEXT - pre);
            }
            n = finish_text(tx, pre, r);
            text = tx;
        }
        const char* sp = memchr(text, ' ', (size_t)n);
        int skip = sp ? (int)(sp - text) + 1 : 0;
        if (ln + n > (int)sizeof(lb) || bn + n - skip > (int)sizeof(bb)) {
            out_batch(lb, ln, bb, bn);
            ln = bn = 0;
            report_drops();
        }
        memcpy(lb + ln, text, (size_t)n);
        ln += n;
        memcpy(bb + bn, text + skip, (size_t)(n - skip));
        bn += n - skip;
        if (s_line_hook != NULL) {
            s_line_hook(text + skip); /* NUL-terminated */
        }
        __atomic_store_n(&sl->state, 0, __ATOMIC_RELEASE);
        t++;
        __atomic_store_n(&s_tail, t, __ATOMIC_RELEASE);
    }
    out_batch(lb, ln, bb, bn);
    report_drops();
}

/* Switch c1probe=1 (Debug mode, with the cost counters): reads the tick counter in a loop at the writer's priority on
 * core 1. A step between two reads of more than 30 us was a time the thread was not running (a higher-priority thread, the
 * system, the app's CPU limit, or the writer at the same priority); the sum of those steps over the window is printed with
 * the dbgcost line. It uses the idle time of core 1, so a run with it is a measurement, not a performance run. */
static void c1probe_main(void* arg) {
    (void)arg;
    plat_thread_register("c1probe", 8 * 1024);
    const u64 gap_min = 30ull * (PLAT_TICKS_PER_SEC / 1000000u);
    u64 last = svcGetSystemTick();
    while (!__atomic_load_n(&s_writer_stop, __ATOMIC_ACQUIRE)) {
        u64 now = svcGetSystemTick();
        u64 d = now - last;
        last = now;
        if (d > gap_min) {
            __atomic_fetch_add(&s_c1_gap_ticks, d, __ATOMIC_RELAXED);
            if (d > __atomic_load_n(&s_c1_gap_max, __ATOMIC_RELAXED)) {
                __atomic_store_n(&s_c1_gap_max, d, __ATOMIC_RELAXED);
            }
        } else {
            __atomic_fetch_add(&s_c1_run_ticks, d, __ATOMIC_RELAXED);
        }
    }
}

static void writer_main(void* arg) {
    (void)arg;
    plat_crash_install_thread();
    plat_thread_register("log", 32 * 1024);
    u64 last_sync = svcGetSystemTick(), last_accept = 0;
    for (;;) {
        int woke = LightEvent_WaitTimeout(&s_wake, 250000000LL) == 0;
        while (__atomic_load_n(&s_test_stall, __ATOMIC_ACQUIRE) && !__atomic_load_n(&s_writer_stop, __ATOMIC_ACQUIRE)) {
            svcSleepThread(100000000LL); /* test only: no drain, no progress, the queue fills */
        }
        u64 t_in = s_cost_on ? svcGetSystemTick() : 0;
        if (woke) {
            /* A line arrived: wait a little so one wake drains a burst (one SD write and one send for the window's
             * lines, not one each). The writer is on core 1 at the lowest priority; the log is 25 ms later. */
            svcSleepThread(25000000LL);
        }
        LightLock_Lock(&s_drain_lock);
        if (!__atomic_load_n(&s_crashed, __ATOMIC_ACQUIRE)) {
            u64 d0 = s_cost_on ? svcGetSystemTick() : 0;
            drain_locked();
            if (s_cost_on) {
                __atomic_fetch_add(&s_c_drain_ticks, svcGetSystemTick() - d0, __ATOMIC_RELAXED);
            }
        }
        LightLock_Unlock(&s_drain_lock);
        if (__atomic_load_n(&s_crashed, __ATOMIC_ACQUIRE)) {
            LightEvent_Signal(&s_flushed);
        }
        u64 now = svcGetSystemTick();
        int stop = __atomic_load_n(&s_writer_stop, __ATOMIC_ACQUIRE);
        if (s_dirty && s_log_fd >= 0 && (stop || now - last_sync >= SD_SYNC_SECONDS * PLAT_TICKS_PER_SEC)) {
            fsync(s_log_fd);
            s_dirty = 0;
            last_sync = now;
        }
        /* The accept after the drain: the lines are out of the queue before a slow soc call (it can take a whole poll of
         * the update server, 200 ms, and more) holds the writer. */
        if (!stop && now - last_accept >= PLAT_TICKS_PER_SEC / 2) { /* accept is a soc IPC call: twice a second is enough */
            last_accept = now;
            u64 a0 = s_cost_on ? svcGetSystemTick() : 0;
            accept_client();
            if (s_cost_on) {
                u64 dt = svcGetSystemTick() - a0;
                __atomic_fetch_add(&s_c_accepts, 1, __ATOMIC_RELAXED);
                __atomic_fetch_add(&s_c_accept_ticks, dt, __ATOMIC_RELAXED);
                if (dt > __atomic_load_n(&s_c_accept_max, __ATOMIC_RELAXED)) {
                    __atomic_store_n(&s_c_accept_max, dt, __ATOMIC_RELAXED);
                }
            }
        }
        if (s_cost_on) {
            __atomic_fetch_add(&s_c_wakes, 1, __ATOMIC_RELAXED);
            __atomic_fetch_add(&s_c_writer_ticks, svcGetSystemTick() - t_in, __ATOMIC_RELAXED);
        }
        if (stop) {
            return;
        }
    }
}

void plat_log_start_writer(void) {
    if (s_writer != NULL || s_off) {
        return; /* retail mode: no queue memory, no thread */
    }
    s_cost_on = plat_debug() && (plat_switch_int("gxthreadstats", 0) > 0 || plat_switch_has("dbgcost"));
    s_slots = plat_place_alloc(PLAT_PLACE_LOG, sizeof(Slot) * SLOTS, 64);
    if (s_slots == NULL) {
        plat_fatal("log: no memory for the log queue");
    }
    memset(s_slots, 0, sizeof(Slot) * SLOTS);
    /* Core 1 only, at the lowest priority: all SD access at run time is on core 1 (plat/sdio.c),
     * so the game thread on core 0 and the render thread on core 2 never wait on the card.
     * No fallback to another core: without the thread the log stays direct. */
    s_writer = threadCreate(writer_main, NULL, 32 * 1024, 0x3F, 1, false);
    if (s_writer == NULL) {
        PLOG_E("log: writer thread not created, the log stays direct");
        return;
    }
    __atomic_store_n(&s_writer_on, 1, __ATOMIC_RELEASE);
    PLOG_I("log: writer thread on core 1");
    if (s_cost_on && plat_switch_has("c1probe")) {
        s_c1_probe_on = threadCreate(c1probe_main, NULL, 8 * 1024, 0x3F, 1, false) != NULL;
        PLOG_I("c1probe: core 1 probe thread %s (a measurement: it takes the idle time of core 1)", s_c1_probe_on ? "on" : "refused");
    }
}

/* Exit controller, E8 start, before the jobs: from now no plat_vlog call blocks on I/O (card, socket, console). Lines
 * go to the RAM ring (or are dropped and counted). The writer thread (if on) still drains what is queued; plat_log_stop
 * does the last bounded drain. Safe against a concurrent plat_log_stop. */
void plat_log_exit_quiesce(void) {
    __atomic_store_n(&s_quiesce, 1, __ATOMIC_RELEASE);
}

/* The hang watch (plat/crash.c health check, once per second, counters only): head and tail of the line queue. 1 when the
 * writer is meant to drain (on, no crash, no exit quiesce). The writer is stuck when head != tail and tail does not move. */
int plat_log_progress(uint32_t* head, uint32_t* tail) {
    *head = __atomic_load_n(&s_head, __ATOMIC_RELAXED);
    *tail = __atomic_load_n(&s_tail, __ATOMIC_RELAXED);
    return __atomic_load_n(&s_writer_on, __ATOMIC_ACQUIRE) && !__atomic_load_n(&s_crashed, __ATOMIC_ACQUIRE) &&
           !__atomic_load_n(&s_quiesce, __ATOMIC_ACQUIRE);
}

/* The writer is stuck on the card or the socket: from here the crash path writes nothing there (ring and screen only),
 * and the exit does not wait for the writer's drain lock. */
void plat_log_io_suspect(void) {
    __atomic_store_n(&s_io_suspect, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&s_quiesce, 1, __ATOMIC_RELEASE);
}

void plat_log_hangtest(void) {
    PLOG_W("hangtest=log: the log writer stops draining now");
    __atomic_store_n(&s_test_stall, 1, __ATOMIC_RELEASE);
}

void plat_log_stop(void) {
    if (s_writer == NULL) {
        return;
    }
    if (__atomic_load_n(&s_crashed, __ATOMIC_ACQUIRE)) {
        return; /* the crash path wrote the queue in its own thread and left the drain lock taken: the writer stays off */
    }
    __atomic_store_n(&s_writer_stop, 1, __ATOMIC_RELEASE);
    LightEvent_Signal(&s_wake);
    threadJoin(s_writer, (u64)plat_exit_clamp_ms(2000) * 1000000ULL);
    __atomic_store_n(&s_writer_on, 0, __ATOMIC_RELEASE);
    if (__atomic_load_n(&s_io_suspect, __ATOMIC_ACQUIRE)) {
        return; /* the writer is stuck in I/O and holds the drain lock: no drain, no sync, no wait */
    }
    LightLock_Lock(&s_drain_lock);
    drain_locked();
    LightLock_Unlock(&s_drain_lock);
    if (s_log_fd >= 0) {
        fsync(s_log_fd);
    }
    if (s_listen_fd >= 0) {
        close(s_listen_fd);
        s_listen_fd = -1;
    }
    if (s_soc_up) {
        socExit();
        s_soc_up = 0;
        free(s_soc_buffer);
        s_soc_buffer = NULL;
    }
}

/* The exit controller: everything queued so far goes to the card file and the live socket now, on the caller's thread
 * (the writer lags by up to 275 ms). No fsync (the card). Nothing when the writer is off or a crash owns the drain. */
void plat_log_flush_now(void) {
    if (!__atomic_load_n(&s_writer_on, __ATOMIC_ACQUIRE) || __atomic_load_n(&s_crashed, __ATOMIC_ACQUIRE)) {
        return;
    }
    if (LightLock_TryLock(&s_drain_lock) != 0) {
        return; /* the writer is draining right now */
    }
    drain_locked();
    LightLock_Unlock(&s_drain_lock);
}

void plat_log_crash_flush(void) {
    if (!__atomic_load_n(&s_writer_on, __ATOMIC_ACQUIRE)) {
        return;
    }
    if (__atomic_load_n(&s_io_suspect, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&s_crashed, 1, __ATOMIC_RELEASE); /* the queue is not drained: the card or socket may block */
        __atomic_store_n(&s_writer_on, 0, __ATOMIC_RELEASE);
        return;
    }
    __atomic_store_n(&s_crashed, 1, __ATOMIC_RELEASE);
    plat_sd_crashed();
    int got = LightLock_TryLock(&s_drain_lock) == 0;
    if (!got) {
        LightEvent_WaitTimeout(&s_flushed, 500000000LL);
        got = LightLock_TryLock(&s_drain_lock) == 0;
    }
    if (got) {
        drain_locked(); /* the lock stays taken: the writer must not run again */
        if (s_log_fd >= 0) {
            fsync(s_log_fd);
        }
    }
    __atomic_store_n(&s_writer_on, 0, __ATOMIC_RELEASE);
}

int plat_log_sd_on(void) { return s_logsd; }

void plat_log_crash_sync(void) {
    if (__atomic_load_n(&s_io_suspect, __ATOMIC_ACQUIRE)) {
        return;
    }
    if (s_log_fd >= 0) {
        fsync(s_log_fd);
    }
    if (s_crashlog_fd >= 0) {
        fsync(s_crashlog_fd);
    }
}

void plat_log_crash_close(void) {
    if (__atomic_load_n(&s_io_suspect, __ATOMIC_ACQUIRE)) {
        return;
    }
    if (s_crashlog_fd >= 0) {
        fsync(s_crashlog_fd);
        close(s_crashlog_fd);
        s_crashlog_fd = -1;
    }
    if (s_log_fd >= 0) {
        fsync(s_log_fd);
        close(s_log_fd);
        s_log_fd = -1;
    }
}

void plat_log_always(const char* fmt, ...) {
    char line[SLOT_TEXT];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line) - 1, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if (n > (int)sizeof(line) - 2) {
        n = (int)sizeof(line) - 2;
    }
    if (!PLAT_RETAIL_BUILD && s_max >= PLAT_LOG_INFO && s_ready) {
        plat_log(PLAT_LOG_INFO, "%s", line);
        return;
    }
    line[n++] = '\n';
    plat_sd_append("latest.log", line, (size_t)n);
}

/* At a crash, with latest.log not on the card: the last CRASH_TAIL_BYTES of the RAM log go to crashlog.txt, which then
 * also gets the crash lines (plat_crash_line), so the lines before the crash are kept. The crashing thread does it:
 * no allocation, no lock, plain open and write like the crash library's own crash.txt. The log lines the other
 * threads add meanwhile may be cut or missing; the copy is of the buffer as it is. */
static void crash_save_tail(void) {
    if (!s_ready || s_logsd || __atomic_load_n(&s_io_suspect, __ATOMIC_ACQUIRE)) {
        return;
    }
    s_crashlog_fd = open("crashlog.txt", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (s_crashlog_fd < 0) {
        return;
    }
    u32 pos = __atomic_load_n(&s_lb_pos, __ATOMIC_ACQUIRE), mask = s_lb_size - 1;
    u32 have = pos < s_lb_size ? pos : s_lb_size;
    u32 take = have < CRASH_TAIL_BYTES ? have : CRASH_TAIL_BYTES;
    static const char head[] = "-- crashlog: the last log lines before the crash (latest.log is not on the card) --\n";
    write(s_crashlog_fd, head, sizeof(head) - 1);
    for (u32 off = pos - take; off != pos;) {
        u32 idx = off & mask;
        u32 chunk = s_lb_size - idx;
        if (chunk > pos - off) {
            chunk = pos - off;
        }
        if (write(s_crashlog_fd, s_lb + idx, chunk) <= 0) {
            break;
        }
        off += chunk;
    }
    static const char mid[] = "\n-- the crash --\n";
    write(s_crashlog_fd, mid, sizeof(mid) - 1);
}

/* The crash library's line sink (plat/crash.c). The library itself writes
 * crash.txt (appended, kept across boots) and the debugger channel. */
void plat_crash_line(const char* s, int n) {
    static int flushed;
    plat_sd_crashed();
    if (!flushed) {
        flushed = 1;
        plat_log_crash_flush();
        crash_save_tail();
    }
    if (s_crashlog_fd >= 0) {
        write(s_crashlog_fd, s, (size_t)n);
    }
    ring_add(s, n); /* the RAM log (devupdate's latest.log while it is off the card) shows the crash lines too */
    const int io = !__atomic_load_n(&s_io_suspect, __ATOMIC_ACQUIRE);
    if (io && s_log_fd >= 0) {
        write(s_log_fd, s, (size_t)n); /* no fsync per line (tens of ms each on the card): plat_log_crash_sync */
    }
    if (io && s_client >= 0) {
        send(s_client, s, (size_t)n, MSG_DONTWAIT);
    }
    if (plat_console_trylock()) {
        console_write(s, (size_t)n);
        plat_console_unlock();
    }
}
