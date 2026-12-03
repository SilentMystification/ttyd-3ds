/* Disc image reads (see include/plat/disc.h). */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "plat/disc.h"
#include "plat/discfmt.h"
#include "plat_internal.h"

#define QUEUE 64

typedef struct {
    uint64_t offset;
    void* buf;
    uint32_t size;
    PlatDiscDone done;
    void* ctx;
    int core; /* the requester's core, for sdstats */
} Request;

static Handle s_file;
static int s_open;
static LightLock s_read_lock; /* one FSFILE_Read at a time on the handle */
static Request s_queue[QUEUE];
static uint32_t s_head, s_tail;
static LightLock s_queue_lock;
static LightEvent s_queue_event;
static Thread s_thread;
static uint32_t s_reads;
static uint64_t s_bytes;
static uint64_t s_sd_ticks;
static uint64_t s_size; /* the size of the disc the reads see (not the file, for a compressed image) */
static Discfmt* s_fmt;  /* NULL: a plain image, read straight from the file */
static char s_name[DISCFMT_NAME_MAX];
static char s_near_name[DISCFMT_NAME_MAX]; /* a disc found but refused, for the error screen */
static char s_near_why[DISCFMT_REASON_MAX];

/* Switch discra=KB: a read-ahead window on the io thread. A small read that begins where the previous read
 * ended (a sequential run of small reads) reads KB kilobytes from there in one call and answers the next
 * reads from memory. Reads over RA_MAX_REQ and non-sequential reads go straight to the card. The image is
 * read-only, so the window never needs invalidating. */
#define RA_MAX_REQ (64u * 1024u)
static uint8_t* s_ra_buf;
static uint32_t s_ra_cap; /* bytes; 0 off */
static uint64_t s_ra_off; /* disc offset of s_ra_buf[0] */
static uint32_t s_ra_len;
static uint64_t s_last_end = ~0ull;
static uint32_t s_ra_hits;

static int32_t read_now(uint64_t offset, void* buf, uint32_t size) {
    if (!s_open) {
        return -1;
    }
    uint32_t got = 0;
    LightLock_Lock(&s_read_lock);
    if (s_fmt != NULL) {
        /* A compressed image: the format layer reads and expands the blocks. Bounds are its job. */
        int32_t g = discfmt_read(s_fmt, offset, buf, size);
        s_reads++;
        if (g >= 0) {
            s_bytes += (uint32_t)g;
        }
        LightLock_Unlock(&s_read_lock);
        if (g < 0) {
            PLOG_E("disc: read of %lu bytes at %llx failed (%d)", (unsigned long)size, (unsigned long long)offset, (int)g);
            return -2;
        }
        return g;
    }
    if (s_ra_cap != 0 && size <= RA_MAX_REQ) {
        if (offset >= s_ra_off && offset + size <= s_ra_off + s_ra_len) {
            memcpy(buf, s_ra_buf + (offset - s_ra_off), size);
            s_ra_hits++;
            s_last_end = offset + size;
            LightLock_Unlock(&s_read_lock);
            return (int32_t)size;
        }
        if (offset == s_last_end || (offset > s_last_end && offset - s_last_end <= 4096)) {
            uint32_t want = s_ra_cap;
            if (offset + want > s_size) {
                want = s_size > offset ? (uint32_t)(s_size - offset) : 0;
            }
            if (want >= size) {
                uint32_t g = 0;
                uint64_t t1 = svcGetSystemTick();
                Result rr = FSFILE_Read(s_file, &g, offset, s_ra_buf, want);
                s_sd_ticks += svcGetSystemTick() - t1;
                s_reads++;
                s_bytes += g;
                if (R_SUCCEEDED(rr) && g >= size) {
                    s_ra_off = offset;
                    s_ra_len = g;
                    memcpy(buf, s_ra_buf, size);
                    s_last_end = offset + size;
                    LightLock_Unlock(&s_read_lock);
                    return (int32_t)size;
                }
                s_ra_len = 0;
            }
        }
    }
    s_last_end = offset + size;
    uint64_t t0 = svcGetSystemTick();
    Result r = FSFILE_Read(s_file, &got, offset, buf, size);
    s_sd_ticks += svcGetSystemTick() - t0;
    s_reads++;
    s_bytes += got;
    LightLock_Unlock(&s_read_lock);
    if (R_FAILED(r)) {
        PLOG_E("disc: read of %lu bytes at %llx failed %08lx", (unsigned long)size, (unsigned long long)offset,
               (unsigned long)r);
        return -2;
    }
    return (int32_t)got;
}

/* Cores 0 and 2 never touch the card: their reads wait for the io thread on core 1 (this blocks
 * the caller, which is the game's own synchronous read by design). Boot-time reads before the
 * thread exists, and reads from core 1, run in place. */
static int on_io_core(void) { return s_thread == NULL || plat_sd_core() == 1; }

typedef struct {
    LightEvent ev;
    int32_t result;
} Wait;

static void wait_done(void* ctx, int32_t result) {
    Wait* w = ctx;
    w->result = result;
    LightEvent_Signal(&w->ev);
}

int32_t plat_disc_read(uint64_t offset, void* buf, uint32_t size) {
    if (!s_open) {
        return -1;
    }
    if (on_io_core()) {
        plat_sd_note_disc(plat_sd_core(), size);
        return read_now(offset, buf, size);
    }
    Wait w;
    LightEvent_Init(&w.ev, RESET_ONESHOT);
    while (plat_disc_read_async(offset, buf, size, wait_done, &w) != 0) {
        svcSleepThread(1000000); /* queue full */
    }
    LightEvent_Wait(&w.ev);
    return w.result;
}

/* Switch discbatch=1: requests queued behind the one being read that continue it on the disc and in memory
 * (offset and buffer both follow on) are read in the same FSFILE_Read, straight into the first buffer. Each
 * request still completes in order with its own result. */
#define BATCH_MAX_BYTES (4u * 1024u * 1024u)
static int s_batch = -1;
static uint32_t s_merged; /* requests that rode along in another's read */

static int s_io_quit; /* plat_disc_stop */

static void io_thread(void* arg) {
    (void)arg;
    plat_crash_install_thread();
    plat_thread_register("dvd", 16 * 1024);
    if (s_batch < 0) {
        s_batch = plat_switch_has("discbatch");
    }
    for (;;) {
        LightLock_Lock(&s_queue_lock);
        while (s_head == s_tail) {
            LightLock_Unlock(&s_queue_lock);
            if (__atomic_load_n(&s_io_quit, __ATOMIC_ACQUIRE)) {
                return;
            }
            LightEvent_Wait(&s_queue_event);
            LightLock_Lock(&s_queue_lock);
        }
        Request req = s_queue[s_tail % QUEUE];
        uint32_t n = 1;
        uint32_t total = req.size;
        if (s_batch) {
            while (s_tail + n != s_head) {
                const Request* nx = &s_queue[(s_tail + n) % QUEUE];
                if (nx->offset != req.offset + total || nx->buf != (uint8_t*)req.buf + total || total + nx->size > BATCH_MAX_BYTES) {
                    break;
                }
                total += nx->size;
                n++;
            }
        }
        LightLock_Unlock(&s_queue_lock);
        plat_sd_note_disc(req.core, req.size);
        if (n == 1) {
            int32_t result = read_now(req.offset, req.buf, req.size);
            LightLock_Lock(&s_queue_lock);
            s_tail++;
            LightLock_Unlock(&s_queue_lock);
            if (req.done != NULL) {
                req.done(req.ctx, result);
            }
            continue;
        }
        int32_t got = read_now(req.offset, req.buf, total);
        s_merged += n - 1;
        uint32_t pos = 0;
        for (uint32_t i = 0; i < n; i++) {
            LightLock_Lock(&s_queue_lock);
            Request r = s_queue[s_tail % QUEUE];
            s_tail++;
            LightLock_Unlock(&s_queue_lock);
            int32_t result = got < 0 ? got : (got > (int32_t)pos ? (got - (int32_t)pos < (int32_t)r.size ? got - (int32_t)pos : (int32_t)r.size) : 0);
            pos += r.size;
            if (r.done != NULL) {
                r.done(r.ctx, result);
            }
        }
    }
}

/* Exit path (plat_quit): the queued reads finish, then the file thread ends and is joined (bounded). */
void plat_disc_stop(void) {
    if (!s_open || s_thread == NULL) {
        return;
    }
    __atomic_store_n(&s_io_quit, 1, __ATOMIC_RELEASE);
    LightEvent_Signal(&s_queue_event);
    if (threadJoin(s_thread, 2000000000ULL) == 0) {
        threadFree(s_thread);
        s_thread = NULL;
    } else {
        PLOG_W("disc: file thread did not end in 2 s, left running");
    }
}

int plat_disc_read_async(uint64_t offset, void* buf, uint32_t size, PlatDiscDone done, void* ctx) {
    LightLock_Lock(&s_queue_lock);
    if (s_head - s_tail >= QUEUE) {
        LightLock_Unlock(&s_queue_lock);
        return -1;
    }
    s_queue[s_head % QUEUE] = (Request){offset, buf, size, done, ctx, plat_sd_core()};
    s_head++;
    LightLock_Unlock(&s_queue_lock);
    LightEvent_Signal(&s_queue_event);
    return 0;
}

/* ---- finding the image ---- */

#define MAX_CAND 24    /* disc images considered in the folder */
#define MAX_SCANNED 96 /* directory entries looked at */

static int32_t file_read_cb(void* ctx, uint64_t off, void* buf, uint32_t n) {
    uint32_t got = 0;
    Result r = FSFILE_Read(*(Handle*)ctx, &got, off, buf, n);
    return R_FAILED(r) ? -1 : (int32_t)got;
}

static int open_named(const char* name, Handle* h) {
    char path[DISCFMT_NAME_MAX + 16];
    snprintf(path, sizeof(path), "/3ds/ttyd/%s", name);
    return R_FAILED(FSUSER_OpenFileDirectly(h, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""), fsMakePath(PATH_ASCII, path),
                                            FS_OPEN_READ, 0))
               ? -1
               : 0;
}

/* The extension is only a hint for the log: a file with a disc extension that is no disc is reported, any other
 * file that is no disc (options.txt, logs, saves) is skipped without a line. */
static int disc_extension(const char* name) {
    static const char* const ext[] = {".iso", ".gcm", ".ciso", ".gcz", ".rvz", ".wia", ".nkit", ".img"};
    size_t n = strlen(name);
    for (size_t i = 0; i < sizeof(ext) / sizeof(ext[0]); i++) {
        size_t e = strlen(ext[i]);
        if (n > e) {
            const char* p = name + n - e;
            size_t k = 0;
            while (k < e && ((p[k] | 0x20) == ext[i][k])) {
                k++;
            }
            if (k == e) {
                return 1;
            }
        }
    }
    return 0;
}

/* sdmc:/3ds/ttyd/disc.txt: one line, the file name to prefer when several images fit this build. */
static void read_preferred(char* out, int n) {
    out[0] = '\0';
    FILE* f = fopen("disc.txt", "r");
    if (f == NULL) {
        return;
    }
    if (fgets(out, n, f) == NULL) {
        out[0] = '\0';
    }
    fclose(f);
    size_t l = strlen(out);
    while (l > 0 && (out[l - 1] == '\n' || out[l - 1] == '\r' || out[l - 1] == ' ')) {
        out[--l] = '\0';
    }
}

/* Looks at every file in the folder, the header only, and picks the image for this build. */
static int find_image(const char* want_id, int want_rev) {
    static DiscCand cand[MAX_CAND];
    int n = 0, scanned = 0;
    char prefer[DISCFMT_NAME_MAX];
    read_preferred(prefer, sizeof(prefer));
    DIR* d = opendir(".");
    if (d == NULL) {
        PLOG_E("disc: cannot list sdmc:/3ds/ttyd");
        return -1;
    }
    struct dirent* de;
    while ((de = readdir(d)) != NULL && scanned < MAX_SCANNED && n < MAX_CAND) {
        struct stat st;
        scanned++;
        if (de->d_name[0] == '.' || strlen(de->d_name) >= DISCFMT_NAME_MAX || stat(de->d_name, &st) != 0 || !S_ISREG(st.st_mode) ||
            (uint64_t)st.st_size < DISCFMT_HEAD) {
            continue;
        }
        Handle h;
        if (open_named(de->d_name, &h) != 0) {
            continue;
        }
        DiscfmtInfo info;
        const char* why = "";
        Discfmt* f = discfmt_open(file_read_cb, &h, (uint64_t)st.st_size, &info, &why);
        discfmt_close(f);
        FSFILE_Close(h);
        if (f == NULL && !disc_extension(de->d_name) && (info.kind == DISCFMT_UNKNOWN || info.kind == DISCFMT_ISO)) {
            continue; /* not a disc by its name and no known image magic */
        }
        DiscCand* c = &cand[n++];
        memset(c, 0, sizeof(*c));
        snprintf(c->name, sizeof(c->name), "%s", de->d_name);
        c->mtime = (int64_t)st.st_mtime;
        c->kind = info.kind;
        if (f == NULL) {
            if (info.kind == DISCFMT_UNKNOWN || info.kind == DISCFMT_ISO) {
                snprintf(c->reject, sizeof(c->reject), "%s", why);
            } else {
                snprintf(c->reject, sizeof(c->reject), "%s (%s)", why, discfmt_kind_name(info.kind));
            }
        } else {
            memcpy(c->id, info.id, sizeof(c->id));
            c->revision = info.revision;
        }
    }
    closedir(d);
    int near = -1;
    const char* how = "";
    int pick = discfmt_pick(cand, n, want_id, want_rev, prefer, &near, &how);
    PLOG_I("disc: %d image file(s) in sdmc:/3ds/ttyd for %s rev %d%s%s", n, want_id != NULL ? want_id : "any region", want_rev,
           prefer[0] != '\0' ? ", disc.txt prefers " : "", prefer);
    for (int i = 0; i < n; i++) {
        if (i == pick) {
            PLOG_I("disc: candidate %s: %s %s rev %d, chosen (%s)", cand[i].name, discfmt_kind_name(cand[i].kind), cand[i].id, cand[i].revision, how);
        } else {
            PLOG_W("disc: candidate %s: rejected, %s", cand[i].name, cand[i].reject);
        }
    }
    if (pick < 0) {
        /* the first refused disc that could be read, else the first refused file: for the error screen */
        int w = near >= 0 ? near : (n > 0 ? 0 : -1);
        if (w >= 0) {
            snprintf(s_near_name, sizeof(s_near_name), "%s", cand[w].name);
            snprintf(s_near_why, sizeof(s_near_why), "%s", cand[w].reject);
            return -2;
        }
        return -1;
    }
    snprintf(s_name, sizeof(s_name), "%s", cand[pick].name);
    return 0;
}

int plat_disc_open_id(const char* want_id, int want_rev, uint64_t* size_out) {
    if (s_open) {
        if (size_out != NULL) {
            *size_out = s_size;
        }
        return 0;
    }
    LightLock_Init(&s_read_lock);
    LightLock_Init(&s_queue_lock);
    LightEvent_Init(&s_queue_event, RESET_ONESHOT);
    int rc = find_image(want_id, want_rev);
    if (rc != 0) {
        return rc;
    }
    if (open_named(s_name, &s_file) != 0) {
        PLOG_E("disc: cannot open sdmc:/3ds/ttyd/%s", s_name);
        return -1;
    }
    uint64_t size = 0;
    FSFILE_GetSize(s_file, &size);
    DiscfmtInfo info;
    const char* why = "";
    s_fmt = discfmt_open(file_read_cb, &s_file, size, &info, &why);
    if (s_fmt == NULL) {
        PLOG_E("disc: %s: %s", s_name, why);
        FSFILE_Close(s_file);
        return -1;
    }
    if (info.kind == DISCFMT_ISO) {
        discfmt_close(s_fmt); /* a plain image is read straight from the file, as before */
        s_fmt = NULL;
    }
    s_size = info.logical_size;
    int ra_kb = plat_switch_int("discra", 0);
    if (ra_kb > 0) {
        s_ra_cap = (uint32_t)ra_kb * 1024u;
        s_ra_buf = malloc(s_ra_cap);
        if (s_ra_buf == NULL) {
            s_ra_cap = 0;
        }
        PLOG_I("disc: read-ahead %u KB %s", (unsigned)ra_kb, s_ra_buf != NULL ? "on" : "no memory");
    }
    s_open = 1;
    s_thread = threadCreate(io_thread, NULL, 16 * 1024, 0x2C, 1, false);
    if (s_thread == NULL) {
        plat_fatal("disc: no file thread");
    }
    PLOG_I("disc: using sdmc:/3ds/ttyd/%s, %s%s, %llu bytes on the card, disc %llu bytes", s_name, discfmt_kind_name(info.kind),
           info.nkit ? " (NKit)" : "", (unsigned long long)size, (unsigned long long)s_size);
    if (size_out != NULL) {
        *size_out = s_size;
    }
    return 0;
}

int plat_disc_open(uint64_t* size_out) { return plat_disc_open_id(NULL, 0, size_out); }

const char* plat_disc_name(void) { return s_name; }

int plat_disc_refused(char* name, int name_n, char* why, int why_n) {
    if (s_near_name[0] == '\0') {
        return 0;
    }
    snprintf(name, (size_t)name_n, "%s", s_near_name);
    snprintf(why, (size_t)why_n, "%s", s_near_why);
    return 1;
}

uint64_t plat_disc_sd_ticks(void) { return s_sd_ticks; }
uint32_t plat_disc_cache_hits(void) { return s_ra_hits; }
uint32_t plat_disc_merged(void) { return s_merged; }

void plat_disc_stats(uint32_t* reads, uint64_t* bytes) {
    *reads = s_reads;
    *bytes = s_bytes;
}
