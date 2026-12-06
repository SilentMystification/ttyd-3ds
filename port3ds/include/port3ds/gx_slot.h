/* GX state slots (switch posephase, TEMPORARY; docs/PORT_3DS_ICACHE_CORE0.md, section 13).
 *
 * A game function that makes a run of GX setter calls can be split into steps and each step run over a whole batch of
 * items before the next step starts (so the code of one step stays in the 16 KB L1 I-cache while it loops), with the GX
 * stream still identical to the item-by-item order. The setters write `gx` (GxState) and mark the words they wrote
 * (gx_wm), bump the version counters and set the dirty classes; they compare with the state they hold and skip. Nothing
 * else reaches the words side before the next draw. So a step run for item i is captured as a SLOT: the marked words
 * with their new values, the counter increments and the dirty bits. After the steps of the batch have run, the batch
 * REPLAYS in item order: `gx` goes back to the state before the batch, then slot after slot is applied (words written,
 * marks set, counters added) and the item's draw runs live. At every draw `gx` and its marks equal what the item-by-item
 * run had there, provided the steps are independent: a step reads and writes only words that no other step of the
 * batch writes (the compare-and-skip of a setter then sees the same state in both orders). The verify mode checks that.
 *
 * Game-agnostic: the game decides the steps and the items. Game thread only. No draw and no GX call that records
 * (display list, open primitive, gxown, statededup) may run between begin and end: gx_slot_usable() says whether
 * capturing is possible now. */
#ifndef PORT3DS_GX_SLOT_H
#define PORT3DS_GX_SLOT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GX_SLOT_MAX 256 /* slots of one batch */

/* 1 when the setters apply at once and nothing records (the conditions above). */
int gx_slot_usable(void);

/* A batch: remembers `gx` and its marks and counters, then clears the marks and dirty bits for the first capture. */
void gx_slot_begin(void);
/* Capture the GX calls made between open and close into slot `id` (0..GX_SLOT_MAX-1; reopening a slot overwrites it).
 * close returns 0 when the arena overflowed (the batch is then unusable: gx_slot_failed() is 1). */
void gx_slot_open(uint32_t id);
void gx_slot_close(void);
int gx_slot_failed(void);
/* Replay: put `gx` back to the state before the batch, then gx_slot_apply(id) for each slot in the original order. */
void gx_slot_replay(void);
void gx_slot_apply(uint32_t id);
void gx_slot_end(void);

/* Verify (posephase=2): save everything a pose's setters touch, take a sample of the words that were marked (the words
 * the next state event would carry) at each draw point, restore. A sample is a 32-bit hash; `clear` empties the marks
 * and dirty bits as a state event would. gx_slot_vwords returns the number of marked words of the last sample. */
void gx_slot_vsave(void);
void gx_slot_vrestore(void);
uint32_t gx_slot_vsample(int clear, uint32_t* ctr); /* the words hash; *ctr: the dirty bits and counter increments since the last sample */
uint32_t gx_slot_vlast(uint32_t* pairs, uint32_t max); /* the marked words of the last sample: (index, value) pairs */
uint32_t gx_slot_vfull(void); /* the hash of the whole GxState */
/* The largest slot (words) and the arena use of the batches so far, for the stats line. */
void gx_slot_stats(uint32_t* max_slot_words, uint32_t* max_arena_words, uint32_t* batches);

#ifdef __cplusplus
}
#endif

#endif
