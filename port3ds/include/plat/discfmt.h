/* GameCube disc image formats and the choice between several images (plat/discfmt.c).
 *
 * Pure C with no platform calls, so the host test (tools/port3ds/test_discfmt.c) builds it as it is.
 * Supported: plain .iso/.gcm (also .nkit.iso, which Dolphin reads as a plain image), CISO and GCZ.
 * RVZ and WIA are recognised by their magic and reported as unsupported (they need zstd/lzma).
 * An image is identified by its header (game ID at 0, revision at 7, GameCube magic at 0x1C), never by its
 * file name. Every length, block index and block size read from a compressed image is checked against the file
 * size before it is used; a damaged or short file gives an error, never a crash. */
#ifndef PLAT_DISCFMT_H
#define PLAT_DISCFMT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DISCFMT_HEAD 0x440u

typedef enum {
    DISCFMT_ISO = 0,
    DISCFMT_CISO,
    DISCFMT_GCZ,
    DISCFMT_RVZ,
    DISCFMT_WIA,
    DISCFMT_UNKNOWN
} DiscfmtKind;

/* Reads n bytes at off from the file; returns the bytes read (short at the end of the file) or a negative error. */
typedef int32_t (*DiscfmtRead)(void* ctx, uint64_t off, void* buf, uint32_t n);

typedef struct {
    DiscfmtKind kind;
    char id[7];            /* game ID, printable characters only ('?' otherwise) */
    uint8_t revision;
    uint8_t nkit;          /* "NKIT" marker at 0x200 */
    uint64_t logical_size; /* size of the disc the reads see */
    uint8_t head[DISCFMT_HEAD];
} DiscfmtInfo;

typedef struct Discfmt Discfmt;

/* Opens an image of file_size bytes. Returns the handle (to be closed with discfmt_close) or NULL with *why set to
 * a short reason. info is filled as far as the file allowed (kind first). */
Discfmt* discfmt_open(DiscfmtRead rd, void* ctx, uint64_t file_size, DiscfmtInfo* info, const char** why);
/* Reads from the disc's own address space; returns the bytes read (short at its end) or a negative error. */
int32_t discfmt_read(Discfmt* d, uint64_t off, void* buf, uint32_t n);
void discfmt_close(Discfmt* d);
const char* discfmt_kind_name(DiscfmtKind k);

/* Plain inflate of a zlib stream (GCZ blocks); returns the bytes written, or a negative error. Exposed for the test. */
int32_t discfmt_zlib_inflate(const uint8_t* src, uint32_t n, uint8_t* dst, uint32_t cap);

/* ---- choosing among the images found ---- */
#define DISCFMT_NAME_MAX 96
#define DISCFMT_REASON_MAX 112

typedef struct {
    char name[DISCFMT_NAME_MAX];
    int64_t mtime;                    /* any monotonic time stamp; the larger is newer */
    DiscfmtKind kind;
    char id[7];
    uint8_t revision;
    char reject[DISCFMT_REASON_MAX];  /* in: why the open failed (empty = it is a disc). out: why not chosen */
    uint8_t chosen;
} DiscCand;

/* Checks every candidate against the wanted game ID and revision (setting reject on the ones that do not fit)
 * and returns the index of the one to use, or -1. A candidate whose name equals prefer (ignoring case) wins;
 * otherwise the newest mtime wins (equal times: the smaller name). *near (may be NULL) gets the index of a
 * readable disc that was refused for its ID or revision (for the error message), or -1. */
int discfmt_pick(DiscCand* c, int n, const char* want_id, int want_rev, const char* prefer, int* near,
                 const char** how);

#ifdef __cplusplus
}
#endif

#endif
