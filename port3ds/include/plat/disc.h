/* Disc image access for the game side (implemented in plat/disc.c).
 *
 * The user's disc image is any file in sdmc:/3ds/ttyd/ whose header is the game ID and revision this build
 * needs (plat/discfmt.h: plain, CISO and GCZ images); several matches: the name in disc.txt, else the newest.
 * Reads go straight to the SD card through the 3DS file system service (no stdio buffering).
 * Asynchronous reads run on a file thread on core 1 and call `done` there,
 * in FIFO order. */
#ifndef PLAT_DISC_H
#define PLAT_DISC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Finds and opens the image for game ID want_id (6 characters; NULL: any G8M?01) and revision want_rev.
 * Returns 0 and the disc size, -1 when nothing in the folder looks like a disc image or it cannot be read, or -2
 * when disc images exist but none fits (plat_disc_refused names one). */
int plat_disc_open_id(const char* want_id, int want_rev, uint64_t* size_out);
/* The same for any region (revision 0). */
int plat_disc_open(uint64_t* size_out);
/* The file name of the image in use. */
const char* plat_disc_name(void);
/* After -2: a disc file that was refused and why (returns 1 if there is one). */
int plat_disc_refused(char* name, int name_n, char* why, int why_n);
/* Synchronous read; returns the bytes read or a negative error. */
int32_t plat_disc_read(uint64_t offset, void* buf, uint32_t size);
typedef void (*PlatDiscDone)(void* ctx, int32_t result);
/* Queues a read; returns 0, or a negative error when the queue is full. */
int plat_disc_read_async(uint64_t offset, void* buf, uint32_t size, PlatDiscDone done, void* ctx);
/* Reads done since boot and bytes moved (HUD, profiler). */
void plat_disc_stats(uint32_t* reads, uint64_t* bytes);
/* Ticks spent inside the SD card reads themselves (not the queueing), and read-ahead cache hits (switch discra). */
uint64_t plat_disc_sd_ticks(void);
uint32_t plat_disc_cache_hits(void);
/* Requests answered by another request's FSFILE_Read (switch discbatch). */
uint32_t plat_disc_merged(void);

#ifdef __cplusplus
}
#endif

#endif
