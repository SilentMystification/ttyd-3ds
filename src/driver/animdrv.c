// Animation driver: loads the paper animation files (.bin) and their textures, evaluates the
// keyframes and draws the animation poses of Mario, the partners, NPCs and items. Many helpers here
// are inlined into their callers.
#ifdef TARGET_PORT
#include "port_addr.h"
#include "port_formats.h"
#include "port3ds/gamepar.h"
#include "plat/job.h"
#include "plat/plat.h"
#include "port3ds/gxmemo.h"
#include <stddef.h>
#include <stdlib.h>
#else
#define GPL(id) ((void)0) // gameprof sub-scope marks (port3ds/gpsub.h): none in the decomp build
#endif
#include "driver/animdrv.h"
#include <dolphin/os/OSFastCast.h>
#include "driver/dispdrv.h"
#include "driver/mapdrv.h"
#include "mario/mariost.h"
#include "memory.h"
#include "system.h"
#include "addr_word.h"

#include <stdio.h>

#include <string.h>
#include "driver/camdrv.h"
#include "manager/filemgr.h"
#include "himo.h"
#include "libc_decls.h"
#include "version.h"
#include <dolphin/gx.h>
#include <dolphin/mtx.h>
#include <dolphin/os.h>
#include "sdk/texPalette.h"

#define TESTHEAP_SIZE (u32)(1.5 * 1024 * 1024)

/* The draw reads the low 16 bits of each 32-bit index entry through a u16 pointer one halfword in, the
 * big-endian position. The port converts the index tables to native order at load, where the low half is
 * the halfword before that. */
#ifdef TARGET_PORT
#define ANIM_IDX16(p) ((u16) * (const u32*)((const u16*)(p) - 1))
#else
#define ANIM_IDX16(p) (*(p))
#endif
#define PI 3.14159265358979323846264338327950288419716939937510f

//.data
u8 _vivihimoData[3][0x400] ATTRIBUTE_ALIGN(32) = {
    // G5: target .data is 32-aligned
    0x00,
    0x00,
    0x00,
    0x00,
    0x3F,
    0x4C,
    0xCC,
    0xCD,
    0x3F,
    0x99,
    0x99,
    0x9A,
    0x3F,
    0x4C,
    0xCC,
    0xCD,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x3F,
    0x4C,
    0xCC,
    0xCD,
    0x3F,
    0x33,
    0x33,
    0x33,
    0x3F,
    0x00,
    0x00,
    0x00,
    0x3F,
    0x33,
    0x33,
    0x33,
    0x3E,
    0xCC,
    0xCC,
    0xCD,
    0x3F,
    0x33,
    0x33,
    0x33,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x3E,
    0x4C,
    0xCC,
    0xCD,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x3E,
    0x4C,
    0xCC,
    0xCD,
    0x3F,
    0x4C,
    0xCC,
    0xCD,
    0x00,
    0x00,
    0x00,
    0x00,
    0x3F,
    0x4C,
    0xCC,
    0xCD,
    0x00,
    0x00,
    0x00,
    0x00,
    0x3F,
    0x4C,
    0xCC,
    0xCD,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x3F,
    0x4C,
    0xCC,
    0xCD,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x3F,
    0x4C,
    0xCC,
    0xCD,
    0x00,
    0x00,
    0x00,
    0x00,
    0x3F,
    0x4C,
    0xCC,
    0xCD,
    0x00,
    0x00,
    0x00,
    0x00,
    0x3F,
    0x4C,
    0xCC,
    0xCD,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x3F,
    0x4C,
    0xCC,
    0xCD,
    0x3F,
    0x66,
    0x66,
    0x66,
    0x3F,
    0x33,
    0x33,
    0x33,
    0x3F,
    0x19,
    0x99,
    0x9A,
    0x3F,
    0x33,
    0x33,
    0x33,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
    0x3F,
    0x80,
    0x00,
    0x00,
};

#if VERSION <= VERSION_DEMO_JP
// the demo's -sdata 8 puts these in .data, ahead of the chain table
s32 vivihimoTailGroupNo[4] ATTRIBUTE_ALIGN(32) = {0, 2, -1, -1}; // G5: target .sdata is 32-aligned
/**
 * Vivian's hair (himo) swing data for each type:
 * entry 0 none, 1-3 the three blocks of _vivihimoData (two floats per animation),
 * filled from a/vivian.bin when the driver starts.
 */
void* vivihimoData[4] = {
    NULL,
    _vivihimoData[0],
    _vivihimoData[1],
    _vivihimoData[2],
};
#endif

/**
 * The Smorg's 47 body chains as pairs of model joints: the Tattle Log picture and the ending's Smorg scene
 * spread its swarm of small pieces along the line between each pair.
 */
const s32 g_moamoa_chain_max = 0x2F;
MoaChain g_moamoa_chain_tbl[47] = {
    { "joint_00", "jointdai1_A01" },
    { "jointdai1_A01", "jointdai1_A02" },
    { "jointdai1_A02", "jointdai1_A03" },
    { "jointdai1_A03", "jointdai1_A04" },
    { "jointdai1_A04", "jointdai1_A05" },
    { "joint_00", "jointdai1_B01" },
    { "jointdai1_B01", "jointdai1_B02" },
    { "jointdai1_B02", "jointdai1_B03" },
    { "jointdai1_B03", "jointdai1_B04" },
    { "jointdai1_B04", "jointdai1_B05" },
    { "joint_00", "jointdai1_C01" },
    { "jointdai1_C01", "jointdai1_C02" },
    { "jointdai1_C02", "jointdai1_C03" },
    { "jointdai1_C03", "jointdai1_C04" },
    { "jointdai1_C04", "jointdai1_C05" },
    { "joint_00", "jointdai2_01" },
    { "jointdai2_01", "jointdai2_02" },
    { "jointdai2_02", "jointdai2_03" },
    { "jointdai2_03", "jointdai2_04" },
    { "jointdai2_04", "jointdai2_05" },
    { "jointdai2_05", "jointdai2_06" },
    { "jointdai2_06", "jointdai2_07" },
    { "jointdai2_07", "jointdai2_upper01" },
    { "jointdai2_upper01", "jointdai2_upper02" },
    { "jointdai2_upper02", "jointdai2_upper03" },
    { "jointdai2_upper03", "jointdai2_upper04" },
    { "jointdai2_07", "jointdai2_lower01" },
    { "jointdai2_lower01", "jointdai2_lower02" },
    { "jointdai2_lower02", "jointdai2_lower03" },
    { "jointdai2_lower03", "jointdai2_lower04" },
    { "joint_00", "jointasi_A01" },
    { "jointasi_A01", "jointasi_A02" },
    { "jointasi_A02", "jointasi_A03" },
    { "jointasi_A03", "jointasi_A04" },
    { "joint_00", "jointasi_B01" },
    { "jointasi_B01", "jointasi_B02" },
    { "jointasi_B02", "jointasi_B03" },
    { "jointasi_B03", "jointasi_B04" },
    { "joint_00", "jointasi_C01" },
    { "jointasi_C01", "jointasi_C02" },
    { "jointasi_C02", "jointasi_C03" },
    { "jointasi_C03", "jointasi_C04" },
    { "joint_00", "jointasi_D01" },
    { "jointasi_D01", "jointasi_D02" },
    { "jointasi_D02", "jointasi_D03" },
    { "jointasi_D03", "jointasi_D04" },
    { "joint_00", "joint_core" },
};

//.bss
#if VERSION <= VERSION_DEMO_JP
// the demo defines these before animPoseDrawMtx, so its local static mtx is emitted first in .bss (target order mtx, g_modeling_mtx_stack, work, tanfTbl)
f32 tanfTbl[0xB2];
AnimationWork work;
Mtx g_modeling_mtx_stack[32];
#else
extern Mtx g_modeling_mtx_stack[32];
extern AnimationWork work;
extern f32 tanfTbl[0xB2];
#endif

//.sdata
#if VERSION >= VERSION_JP
s32 vivihimoTailGroupNo[4] ATTRIBUTE_ALIGN(32) = {0, 2, -1, -1}; // G5: target .sdata is 32-aligned
/**
 * Vivian's hair (himo) swing data for each type:
 * entry 0 none, 1-3 the three blocks of _vivihimoData (two floats per animation),
 * filled from a/vivian.bin when the driver starts.
 */
void* vivihimoData[4] = {
    NULL,
    _vivihimoData[0],
    _vivihimoData[1],
    _vivihimoData[2],
};
#endif
/** Points at the animation driver's work (files, textures, pose pool, scratch buffers). */
static AnimationWork* wp = &work;
#ifdef TARGET_PORT
// animprejob (see portAnimPreBegin): 1 while early pose evaluations may be outstanding; then every driver access to a
// pose first settles it (waits for the worker, restores the pose's backup).
static int port_apj_live;
static int s_apj_site; // source line of the settling access (statistics)
static u32 s_apj_site_n[96][2];
static void portAnimPreSettle(s32 poseId);
static void portAnimPreSettleAll(void);
#define PORT_APJ_SETTLE(id)            \
    do {                               \
        if (port_apj_live) {           \
            s_apj_site = __LINE__;     \
            portAnimPreSettle(id);     \
        }                              \
    } while (0)
#define PORT_APJ_SETTLE_ALL()          \
    do {                               \
        if (port_apj_live) {           \
            s_apj_site = __LINE__;     \
            portAnimPreSettleAll();    \
        }                              \
    } while (0)
#endif

//.sbss
Mtx* g_modeling_mtx;
s32 g_modeling_mtx_lv;

// local declarations
void animPoseRefresh(void);
static void animPaperPoseDisp(CameraId camId, void* param);
static void animPaperPoseDispSub(s32 unused, AnimationPose* pose);
static void renderProc(s32 shapeId, s32 unused);
static void pushGXModelMtx_JointNode__(AnimPoseNode* node, f32 sx, f32 sy, f32 sz);
static void pushGXModelMtx_TransformNode__(AnimPoseNode* node);
static void evalProc(s32 parentId, s32 groupId);

/** Returns the animation driver's work (files, textures, pose pool, scratch buffers). */
AnimationWork* animGetPtr(void) {
    return wp;
}

/**
 * Current time in milliseconds on the battle render clock (globalTime TRUE) or the field one;
 * pose timing runs on it, so field poses pause while a battle runs.
 */
OSTime animTimeGetTime(BOOL globalTime) {
    if (globalTime == FALSE) {
        return OSTicksToMilliseconds(gp->renderFieldTime);
    }
    return OSTicksToMilliseconds(gp->renderTime);
}

/** Allocates the 1.5 MB per-frame vertex heap on first use and rewinds it. */
static void initTestHeap(void) {
    if (!wp->testHeap) { // allocate 1.5MiB test heap
        wp->testHeap = __memAlloc(HEAP_DEFAULT, TESTHEAP_SIZE);
    }
    wp->testAlloc = wp->testHeap;
}

/** heavily inlined */
static void* testAlloc(u32 size) {
    void* alloc = wp->testAlloc;

    if (size & 31) {
        size += 32 - (size & 31);
    }
    wp->testAlloc += size;
    if (wp->testAlloc >= (u8*)wp->testHeap + TESTHEAP_SIZE) { // need to allocate more
        animPoseRefresh();
        alloc = testAlloc(size);
    }
    return alloc;
}

int printf(const char*, ...);
void _animPoseDrawMtx(AnimationPose* pose, Mtx matrix, s32 xluMode, f32 rotY, f32 scale);
static void animPose_AllocBuffer(AnimationPose* pose);
static void animSetMaterial_Texture(s32 texCount, s32* texIdRemap, AnimPoseTexEntry* pTexEntries, AnimTexMtx* animEntries, s32 texBindsCapacity, AnimTexBind* texBinds, AnimationTextureFile* texFile);
static void dispProc(s32 parentId, s32 groupId, s32 xluStage, s32 nextKeyframe, f32 blend);
static void materialProc(s32 shapeId, s32 xluStage);
/**
 * Boot setup: allocates the pools (64 animation files, 64 texture files, 256 poses,
 * a 1024-vector scratch buffer), the per-frame vertex heap and the tangent table used to bend paper,
 * and loads a/vivian.bin (the hair and tail chain data of Vivian and her sisters)
 * and a/ag2tg.bin (the animation-group to texture-group map).
 */
void animInit(void) {
    int i;
    FileEntry* file;

    wp->totalFiles = 64; // pool sizes: files, textures, poses
    wp->totalTextures = 64;
    wp->totalPoses = 256;
    wp->floatScratchRP = 1024;
    wp->floatScratchWP = 0;
    wp->files = __memAlloc(HEAP_DEFAULT, sizeof(AnimationPoseFile) * wp->totalFiles);
    wp->textures = __memAlloc(HEAP_DEFAULT, sizeof(AnimationTextureFile) * wp->totalTextures);
    wp->poses = __memAlloc(HEAP_DEFAULT, sizeof(AnimationPose) * wp->totalPoses);
    wp->useFloatScratch = 0;
    wp->floatScratch = __memAlloc(HEAP_DEFAULT, sizeof(Vec) * wp->floatScratchRP);

    wp->texObjs[0] = NULL;
    wp->texObjs[1] = NULL;
    wp->curTexObj = NULL;

    wp->texDatas[0] = NULL;
    wp->texDatas[1] = NULL;
    wp->curTexData = NULL;

    wp->paperMtxPtr[0] = NULL;
    wp->paperMtxPtr[1] = NULL;
    wp->paperMtxPtr[2] = NULL;

    wp->paperTexMode0 = 1;
    wp->paperTexMode1 = 1;

    wp->testHeap = NULL;
    wp->inBattle = FALSE;
    initTestHeap(); // inlined

    for (i = 0; i < 0xB2; i++) {
        tanfTbl[i] = (f32)tan((i - 0x59) * 0.017453289f);
    }
    file = fileAllocf(0, "a/vivian.bin");
    if (file) {
        memcpy_as4(vivihimoData[1], *file->data, sizeof(_vivihimoData));
        memcpy_as4(vivihimoTailGroupNo, (u8*)*file->data + sizeof(_vivihimoData), sizeof(vivihimoTailGroupNo));
#ifdef TARGET_PORT
        portSwapU32Run(vivihimoTailGroupNo, sizeof(vivihimoTailGroupNo) / 4); // big-endian s32[4] in the file
#endif
        fileFree(file);
    }
#ifdef TARGET_PORT
    {
        // _vivihimoData holds big-endian f32 words, from a/vivian.bin or (without it) from its initializer, which
        // is the GameCube's bytes. Once per boot (this runs again only on a reset, which reloads the file).
        static BOOL native;
        if (file || !native) {
            portSwapU32Run(_vivihimoData, sizeof(_vivihimoData) / 4);
            native = TRUE;
        }
    }
#endif
    fileSetCurrentArchiveType(0);
    wp->mp_ag2tg = fileAllocf(0, "a/ag2tg.bin");
}

/** Once per frame: queues the offscreen pass that renders the paper (effect overlay) poses. */
void animMain(void) {
    dispEntry(CAMERA_OFFSCREEN, 0.0f, 1, animPaperPoseDisp, NULL);
}

/** The animation file data of pose pose. */
inline AnimationPoseData* animPoseGetBaseData(AnimationPose* pose) {
    return *wp->files[pose->fileId].handle->data;
}

#define animPoseGetBaseData(pose) (*(AnimationPoseData**)(wp->files[(pose)->fileId].handle->data))

/**
 * Allocates the pose's vertex buffers.
 * animPoseGetBaseData is animPoseGetAnimBaseDataPtr for a pose pointer;
 * the original inlines that lookup at every use.
 */
static void animPose_AllocBuffer(AnimationPose* pose) {
    pose->bufferVtxPos = testAlloc(sizeof(Vec) * animPoseGetBaseData(pose)->bufferPosNum);
    pose->vtxArrayPos = testAlloc(sizeof(Vec) * animPoseGetBaseData(pose)->bufferPosNum);

    pose->bufferVtxNrm = testAlloc(sizeof(Vec) * animPoseGetBaseData(pose)->bufferNrmNum);
    pose->vtxArrayNrm = testAlloc(sizeof(Vec) * animPoseGetBaseData(pose)->bufferNrmNum);

    pose->bufferGroupVisibility = testAlloc(sizeof(s8) * animPoseGetBaseData(pose)->bufferVisibilityNum);
    pose->groupVisibility = pose->bufferGroupVisibility;

    pose->bufferNode = testAlloc(sizeof(AnimPoseNode*) * animPoseGetBaseData(pose)->bufferNodeNum);
    pose->nodes = testAlloc(sizeof(AnimPoseNode*) * animPoseGetBaseData(pose)->bufferNodeNum);

    pose->bufferTexAnimEntries = testAlloc(sizeof(AnimTexMtx) * animPoseGetBaseData(pose)->bufferTexAnimNum);
    pose->texAnimEntries = pose->bufferTexAnimEntries;

    pose->lastFrameZero = -1;
}

/** heavily inlined */
void animPoseRefresh(void) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE_ALL();
#endif
    int i;

    initTestHeap(); // inline
    for (i = 0; i < wp->totalPoses; i++) {
        AnimationPose* pose = &wp->poses[i]; // inline
        if (pose->flags) {
            if ((!wp->inBattle || pose->type != 0) && (wp->inBattle || pose->type != 1)) {
                animPose_AllocBuffer(pose);
                pose->lastFrameZero = -1;
            }
        }
    }
}

/** Switches the driver to battle mode and reallocates the vertex buffers of the battle and shared poses. */
void animPoseBattleInit(void) {
    wp->inBattle = TRUE;
    animPoseRefresh();
}

// FAKE: free-file search as an inline: its local p gets a definition-time @ label (numbered above the call-site @ temps), as the target colouring needs; the result goes through q (hit copies p, not-found sets q = NULL before id = -1) so the not-found exit emits `li ptr,0` before `li idx,-1` and the hit keeps its `bne; b` pair
static inline AnimationPoseFile* apeFreeFile(s32* id) {
    AnimationPoseFile* p;
    AnimationPoseFile* q;
    for (id[0] = 0; id[0] < wp->totalFiles; id[0]++) {
        p = &wp->files[id[0]];
        if (!p->active) {
            q = p;
            goto found;
        }
    }
    q = NULL;
    id[0] = -1;
found:
    return q;
}
/**
 * Creates a pose for animation file animName (e.g. "c_kuribo") and returns its id,
 * or -2 if it could not be loaded. type picks the archive and clock: 0 field, 1 battle, 2 shared.
 * Loads the model file and its texture file (sharing ones already loaded),
 * allocates the vertex buffers and resets time, material and turning state;
 * Vivian, Marilyn and Beldam get their hair and tail chain data.
 */
s32 animPoseEntry(const char* animName, s32 type) {
    static s32 _dummy = -1;
    // FAKE: counters and found-slot temps are one-element s32 arrays (IRO scalarizes them into @ window temps, giving the
    // target's `li c,0; mr off,c` loop starts and @ numbering). pc is the pose-loop counter, copied into poseId on a hit
    // (poseId then numbers below pose), and reused as both texture loops' counter (its second web gets a late @ label).
    AnimationPose* t[1];
    AnimationTextureFile* tt[1];
    AnimationPoseFile* file;
    AnimationTextureFile* tex[1];
    AnimationPoseData* data;
    FileEntry* handle;
    s32 poseId[1];
    s32 pc[1];
    s32 fileId[1];
    s32 count;
    s32 gz;
    AnimationPose* pose;
    char textureName[256];
    switch (type) {
        case 0:
            fileSetCurrentArchiveType(1);
            break;

        case 1:
            fileSetCurrentArchiveType(2);
            break;

        case 2:
            fileSetCurrentArchiveType(0);
            break;
    }

    for (pc[0] = 0; pc[0] < wp->totalPoses; pc[0]++) {
        t[0] = &wp->poses[pc[0]];
        if (!t[0]->flags) {
            pose = t[0];
            poseId[0] = pc[0];
            goto have_pose;
        }
    }
    pose = NULL;
    poseId[0] = -1;
have_pose:
    pose->flags |= ANIM_POSE_FLAG_USED;

    pose->references = pose->typeFlags = fileId[0] = 0;
    count = wp->totalFiles;
    for (; fileId[0] < count; fileId[0]++) {
        file = &wp->files[fileId[0]];
        if (file->active) {
            data = *file->handle->data;
            if (!strcmp(data->fileName, animName)) {
                file->references++;
                goto have_file;
            }
        }
    }

    file = apeFreeFile(fileId);
    file->active = 1;

    file->references++;
    file->handle = fileAllocf(5, "%s/%s", "a", animName);
    handle = file->handle;
    if (!file->handle) {
        fileId[0] = -2;
        file->active = 0;
        file->references--;
    } else {
        data = *file->handle->data;
        if (!data) {
            fileFree(handle);
            fileId[0] = -2;
            file->active = 0;
            file->references--;
        } else {
            sprintf(textureName, "%s/%s-", "a", data->textureName);
            count = wp->totalTextures;
            for (pc[0] = 0; pc[0] < count; pc[0]++) {
                tex[0] = &wp->textures[pc[0]];
                if (*((u32*)(&tex[0]->active))) {
                    if (tex[0]->handle) {
                        if (!strcmp(tex[0]->handle->filename, textureName)) {
                            // FAKE: dead int guard (COLOURING W), deleted after colouring; its division temps add the texture pointer/count neighbours (no guard, or one or two of the divisions: animPoseEntry differs)
                            gz = 0;
                            if (gz != 0)
                                pc[0] = (((s32)(AddrWord)tex[0] / count) / (count / (s32)(AddrWord)tex[0])) / ((pc[0] / count) / (count / pc[0]));
                            tex[0]->references++;
                            goto have_texture;
                        }
                    }
                }
            }

            for (pc[0] = 0; pc[0] < wp->totalTextures; pc[0]++) {
                tt[0] = &wp->textures[pc[0]];
                if (!(*((u32*)(&tt[0]->active)))) {
                    tex[0] = tt[0];
                    goto new_texture;
                }
            }
            tex[0] = NULL;
            pc[0] = -1;
        new_texture:
            tex[0]->active = 1;

            tex[0]->references++;
            tex[0]->handle = fileAlloc(textureName, 4);
        have_texture:
            file->textureId = pc[0];
        }
    }
have_file:
    pose->fileId = fileId[0];

    if (pose->fileId == (-2)) {
        pose->flags = 0;
        return -2;
    }
    pose->animId = 0;
    pose->localTime = animTimeGetTime(type);
    pose->lastFrameZero = -1;
    pose->lastFrameTime = 0.0f;
    pose->curKeyValue = 0;
    pose->loopTime = 0.0f;
    pose->peraRotY = 0.0f;
    pose->rotationY = 0.0f;
    pose->peraTargetRotY = 0.0f;
    pose->type = type;
    pose->paperId = -1;
    animPose_AllocBuffer(pose);
    pose->gxCallback = NULL;
    pose->disableDraw = 0;
    pose->materialFlag = 0;
    pose->materialLightFlag = 0;
    pose->materialColor = (GXColor){0xFF, 0xFF, 0xFF, 0xFF};
    pose->materialColor2 = (GXColor){0xFF, 0xFF, 0xFF, 0xFF};
    pose->paperScaleXZ = (pose->paperScaleY = 1.0f);
    pose->paperOfsY = 0.0f;
    pose->localTimeRate = 1.0f;
    PSMTXIdentity(pose->matrix);
    if (!strcmp(animName, "tst_vivi")) {
        pose->vivianType = 1;
        pose->vivianGroupNo = &vivihimoTailGroupNo[0];
    } else if (!strcmp(animName, "c_vivian")) {
        pose->vivianType = 1;
        pose->vivianGroupNo = &vivihimoTailGroupNo[1];
    } else if (!strcmp(animName, "c_maririn")) {
        pose->vivianType = 2;
        pose->vivianGroupNo = &vivihimoTailGroupNo[2];
    } else if (!strcmp(animName, "c_majyorin")) {
        pose->vivianType = 3;
        pose->vivianGroupNo = &vivihimoTailGroupNo[3];
    } else {
        pose->vivianType = 0;
        pose->vivianGroupNo = &_dummy;
    }
    pose->dispCallback = NULL;
    pose->dispUserDataCallback = NULL;
    return poseId[0];
}

/**
 * Returns the shared paper pose for animName in group, creating it if needed and counting another user;
 * -2 if it could not be loaded.
 */
s32 animPaperPoseEntry(const char* animName, s32 group) {
    s32 i;
    AnimationPose* pose;

    i = animPaperPoseGetId(animName, group);
    if (i >= 0) {
        pose = animPoseGetAnimPosePtr(i);
        pose->references++;
        return i;
    }
    i = animPoseEntry(animName, group);
    if (i == -2) {
        return i;
    }
    pose = animPoseGetAnimPosePtr(i);
    pose->typeFlags = ANIM_POSE_TYPE_PAPER | ANIM_POSE_TYPE_SHARED_PAPER;
    pose->references = 0;
    pose->flags |= ANIM_POSE_FLAG_USED;
    return i;
}

const char* animGetTexName(const char* name);

/**
 * Starts loading animation file animName and its textures in group's archive in the background;
 * TRUE once both are loaded (or missing), FALSE while still loading.
 */
BOOL animEffectAsync(const char* animName, u32 group) {
    FileEntry* model;
    FileEntry* anim;
    BOOL ret;

    switch (group) {
        case 0:
            fileSetCurrentArchiveType(1);
            break;
        case 1:
            fileSetCurrentArchiveType(2);
            break;
        case 2:
            fileSetCurrentArchiveType(0);
            break;
    }
    model = fileAsyncf(5, NULL, "%s/%s", "a", animName);
    anim = fileAsyncf(4, NULL, "%s/%s-", "a", animGetTexName(animName));
    if (fileAsyncMissing(model)) {
        ret = TRUE;
    } else if (model == NULL) {
        ret = FALSE;
    } else if (fileAsyncMissing(anim)) {
        ret = TRUE;
    } else if (anim == NULL) {
        ret = FALSE;
    } else {
        ret = TRUE;
    }
    return ret;
}

/** Turns on pose poseId's paper turning (the flat character flips to face its new direction). */
void animPosePeraOn(s32 poseId) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    wp->poses[poseId].flags |= ANIM_POSE_FLAG_PERA;
}

/** Turns off pose poseId's paper turning. */
void animPosePeraOff(s32 poseId) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    wp->poses[poseId].flags &= ~ANIM_POSE_FLAG_PERA;
}

/** Turns on paper turning for pose poseId's paper overlay pose, copying the pose's current turn angles to it. */
void animPosePaperPeraOn(s32 poseId) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    AnimationPose* dst = &wp->poses[wp->poses[poseId].paperId];
    AnimationPose* src = &wp->poses[poseId];

    dst->flags |= ANIM_POSE_FLAG_PERA;
    dst->peraRotY = src->peraRotY;
    dst->rotationY = src->rotationY;
    dst->peraTargetRotY = src->peraTargetRotY;
}

/** Turns off paper turning for pose poseId's paper overlay pose. */
void animPosePaperPeraOff(s32 poseId) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    wp->poses[wp->poses[poseId].paperId].flags &= ~ANIM_POSE_FLAG_PERA;
}

/** Sets how fast pose poseId's animation plays (1.0 normal speed). */
void animPoseSetLocalTimeRate(s32 poseId, f32 localTimeRate) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    AnimationPose* pose = &wp->poses[poseId];
    pose->localTimeRate = localTimeRate;
}

/**
 * Moves pose poseId's animation clock to localTimeFrames frames in (at 60 per second),
 * and its own paper overlay's too.
 */
void animPoseSetLocalTime(s32 poseId, f32 localTimeFrames) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    AnimationPose *pose, *pera;

    pose = &wp->poses[poseId];
    pose->localTime = animTimeGetTime(pose->type) - (u64)(16.666666f * localTimeFrames);
    pose->localTimeInit = pose->localTime;
    if (pose->paperId != -1) {
        pera = &wp->poses[pose->paperId];
        if (!(pera->typeFlags & ANIM_POSE_TYPE_SHARED_PAPER)) {
            pera->localTime = pose->localTime;
        }
    }
}

/** Sets the time pose poseId's animation counts from, in animTimeGetTime milliseconds. */
void animPoseSetStartTime(s32 poseId, OSTime startTime) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    AnimationPose* pose = &wp->poses[poseId];
    pose->localTime = startTime;
}

#define animPosePaperAnimId(pose) ((pose)->paperAnimIdx)
/* An anim name parameter holds a name (an address in main memory, negative as
 * an s32) or an anim index (non-negative). */
#ifdef TARGET_PORT
// Ports: addresses are positive as an s32; a name is an address, an index is small (port_addr.h).
#define ANIM_NAME_INDEX(name) (PORT_IS_ADDR(name) ? -1 : (s32)(AddrWord)(name))
#else
#define ANIM_NAME_INDEX(name) ((s32)(AddrWord)(name))
#endif
#define ANIM_INDEX_NAME(idx) ((const char*)(AddrWord)(idx))
#define animPoseGetBaseDataId(id) (*(AnimationPoseData**)(wp->files[wp->poses[id].fileId].handle->data))

/**
 * Looks up an animation in data: by name, or directly by index when name holds a non-negative index.
 * Unknown names and indices give 0.
 */
inline s32 animPoseGetAnimIdx(AnimationPoseData* data, const char* name) {
    s32 i = ANIM_NAME_INDEX(name);
    s32 count = data->animCount;

    if (i < 0) {
        for (i = 0; i < count; i++) {
            if (!strcmp(data->anims[i].name, name)) {
                return i;
            }
        }
    } else if (i < count) {
        return i;
    }
    return 0;
}

/**
 * Switches pose poseId to animation animName (e.g. "S_1", "W_1"), restarting it from the beginning;
 * with reset FALSE nothing happens if it already plays that animation.
 */
void animPoseSetAnim(s32 poseId, const char* animName, BOOL reset) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    AnimationPose* pose;
    s32 animId;

    pose = &wp->poses[poseId];
    animId = animPoseGetAnimIdx(animPoseGetBaseData(pose), animName);
    if (reset || animId != pose->animId) {
        pose->animId = animId;
        if (pose->paperId != -1 && pose->flags & ANIM_POSE_FLAG_PAPER_RECT_CACHE) {
            pose->flags |= ANIM_POSE_FLAG_PAPER_RECT_DIRTY;
        }
        pose->localTime = animTimeGetTime(pose->type);
        pose->lastFrameZero = -1;
        pose->lastFrameTime = 0.0f;
        pose->curKeyValue = 0;
        pose->loopTime = 0.0f;
    }
}

/** Returns the id of the shared paper pose loaded from animName in group, or -1. */
s32 animPaperPoseGetId(const char* animName, s32 group) {
    AnimationPose* pose;
    s32 i;

    for (i = 0; i < wp->totalPoses; i++) {
        pose = &wp->poses[i];
        if (pose->flags & ANIM_POSE_FLAG_USED && pose->typeFlags & ANIM_POSE_TYPE_PAPER &&
            pose->typeFlags & ANIM_POSE_TYPE_SHARED_PAPER && pose->type == group &&
            !strcmp(animPoseGetBaseData(pose)->fileName, animName)) {
            break;
        }
    }
    if (i == wp->totalPoses) {
        i = -1;
    }
    return i;
}

/**
 * Attaches the shared paper pose animName (from the pose's group, or the shared group) to pose poseId as its
 * paper overlay; NULL detaches it. someflag turns on caching of the overlay's screen rectangle.
 */
void animPoseSetPaperAnimGroup(s32 poseId, const char* animName, BOOL someflag) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    AnimationPose* pose = animPoseGetAnimPosePtr(poseId);

    if (!animName) {
        pose->paperId = -1;
        animPoseSetMaterialLightFlagOff(poseId, ANIM_MATERIAL_LIGHT_PAPER);
        return;
    }
    pose->paperId = animPaperPoseGetId(animName, pose->type);
    if (pose->paperId < 0) {
        pose->paperId = animPaperPoseGetId(animName, 2);
    }
    animPosePaperAnimId(pose) = -1;
    pose->localTimeInit = animTimeGetTime(pose->type);
    if (someflag) {
        pose->flags |= ANIM_POSE_FLAG_PAPER_RECT_CACHE;
        pose->flags |= ANIM_POSE_FLAG_PAPER_RECT_DIRTY;
    } else {
        pose->flags &= ~ANIM_POSE_FLAG_PAPER_RECT_CACHE;
        pose->flags &= ~ANIM_POSE_FLAG_PAPER_RECT_DIRTY;
    }
    animPoseSetMaterialLightFlagOn(poseId, ANIM_MATERIAL_LIGHT_PAPER);
}

/**
 * Plays animation animName of pose poseId's paper overlay, restarting its clock;
 * an overlay of its own (not shared) is evaluated at once.
 */
void animPoseSetPaperAnim(s32 poseId, const char* animName, BOOL reset) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    AnimationPose* pose = animPoseGetAnimPosePtr(poseId);
    AnimationPoseData* data;
    s32 id;
    s32 idx;

    data = animPoseGetAnimBaseDataPtr(pose->paperId);
    idx = animPoseGetAnimIdx(data, animName);
    animPosePaperAnimId(pose) = idx;
    pose->localTimeInit = animTimeGetTime(pose->type);
    id = pose->paperId;
    if (id != -1 && !(animPoseGetAnimPosePtr(id)->typeFlags & ANIM_POSE_TYPE_SHARED_PAPER)) {
        animPoseMain(pose->paperId);
    }
}

void animPoseFileRelease(s32 fileId);

/** Creates a paper overlay pose owned by one pose (not shared), returning its id or -2. */
inline s32 animEffectPoseEntry(const char* animName, s32 group) {
    s32 i;
    AnimationPose* pose;

    i = animPoseEntry(animName, group);
    if (i == -2) {
        return i;
    }
    pose = animPoseGetAnimPosePtr(i);
    pose->typeFlags = ANIM_POSE_TYPE_PAPER;
    pose->references = 0;
    pose->flags |= ANIM_POSE_FLAG_USED;
    return i;
}

/**
 * Gives pose poseId its own paper overlay loaded from animName (e.g. a status or transformation effect),
 * releasing the previous one; NULL removes it.
 * Does nothing if that overlay is already attached with the same someflag (screen rectangle caching).
 */
void animPoseSetEffect(s32 poseId, const char* animName, BOOL someflag) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    AnimationPose* paper;
    AnimationPose* pose = animPoseGetAnimPosePtr(poseId);

    if (pose->paperId != -1) {
        if (animName && !strcmp((*(AnimationPoseData**)(((AnimationPoseFile*)((u8*)wp->files + animPoseGetAnimPosePtr(pose->paperId)->fileId * 16))->handle->data))->fileName, animName) &&
            (s32)((pose->flags >> 1) & 1) == someflag) { // ANIM_POSE_FLAG_PAPER_RECT_CACHE
            return;
        }
        paper = &wp->poses[pose->paperId];
        paper->references--;
        if (paper->references < 0) {
            animPoseFileRelease(paper->fileId);
            paper->flags = 0;
        }
    }
    if (!animName) {
        pose->paperId = -1;
        animPoseSetMaterialLightFlagOff(poseId, ANIM_MATERIAL_LIGHT_PAPER);
        return;
    }
    pose->paperId = animEffectPoseEntry(animName, pose->type);
    animPosePaperAnimId(pose) = -1;
    pose->localTimeInit = animTimeGetTime(pose->type);
    if (someflag) {
        pose->flags |= ANIM_POSE_FLAG_PAPER_RECT_CACHE;
        pose->flags |= ANIM_POSE_FLAG_PAPER_RECT_DIRTY;
    } else {
        pose->flags &= ~ANIM_POSE_FLAG_PAPER_RECT_CACHE;
    }
    animPoseSetMaterialLightFlagOn(poseId, ANIM_MATERIAL_LIGHT_PAPER);
}

/** Plays animation animName on pose poseId's paper overlay, if it has one. */
void animPoseSetEffectAnim(s32 poseId, const char* animName, BOOL reset) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    AnimationPose* pose = &wp->poses[poseId];

    if (pose->paperId != -1) {
        animPoseSetAnim(pose->paperId, animName, reset);
    }
}

/**
 * Sets a GX callback that runs before each of pose poseId's draw stages (to change TEV or blend setup);
 * disableDraw skips the normal drawing.
 */
void animPoseSetGXFunc(s32 poseId, void (*callback)(s32 wXluStage), BOOL disableDraw) {
    AnimationPose* pose = &wp->poses[poseId];
    pose->gxCallback = callback;
    pose->disableDraw = disableDraw;
}

/** Pose poseId's radius from its animation file, in world units. */
f32 animPoseGetRadius(s32 poseId) {
    return 2.0f * animPoseGetAnimBaseDataPtr(poseId)->radius;
}

/** Pose poseId's height from its animation file, in world units. */
f32 animPoseGetHeight(s32 poseId) {
    return 2.0f * animPoseGetAnimBaseDataPtr(poseId)->height;
}

/** How many times pose poseId's current animation has looped (fractional). */
f32 animPoseGetLoopTimes(s32 id) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(id);
#endif
    AnimationPose* pose = &wp->poses[id];
    return pose->loopTime;
}

/**
 * Tells whether pose poseId has finished its paper turn (within 10 degrees of the target),
 * TRUE also when turning is off.
 */
BOOL animPoseGetPeraEnd(s32 poseId) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    AnimationPose* pose = &wp->poses[poseId];

    if (!(pose->flags & ANIM_POSE_FLAG_PERA)) {
        return TRUE;
    }
    if (__fabs(pose->peraTargetRotY - pose->rotationY) < 10.0) {
        return TRUE;
    }
    return FALSE;
}

/** Sets material flag bits mask on pose poseId (draw modifiers such as the event colour or blending). */
void animPoseSetMaterialFlagOn(s32 poseId, u32 mask) {
    AnimationPose* pose = &wp->poses[poseId];
    pose->materialFlag |= mask;
}

/** Clears material flag bits mask on pose poseId. */
void animPoseSetMaterialFlagOff(s32 poseId, u32 mask) {
    AnimationPose* pose = &wp->poses[poseId];
    pose->materialFlag &= ~mask;
}

/** Sets material light flag bits mask on pose poseId (lighting and paper overlay modes). */
void animPoseSetMaterialLightFlagOn(s32 poseId, u32 mask) {
    AnimationPose* pose = &wp->poses[poseId];
    pose->materialLightFlag |= mask;
}

/** Clears material light flag bits mask on pose poseId. */
void animPoseSetMaterialLightFlagOff(s32 poseId, u32 mask) {
    AnimationPose* pose = &wp->poses[poseId];
    pose->materialLightFlag &= ~mask;
}

/**
 * Sets the colour pose poseId is tinted with while ANIM_MATERIAL_FLAG_EVT_COLOR is on (scripts use it to fade or
 * colour characters).
 */
void animPoseSetMaterialEvtColor(s32 poseId, GXColor color) {
    AnimationPose* pose = &wp->poses[poseId];
    pose->materialColor = color;
}

/** Pose poseId's material flags. */
u32 animPoseGetMaterialFlag(s32 poseId) {
    AnimationPose* pose = &wp->poses[poseId];
    return pose->materialFlag;
}

/** Pose poseId's material light flags. */
u32 animPoseGetMaterialLightFlag(s32 poseId) {
    AnimationPose* pose = &wp->poses[poseId];
    return pose->materialLightFlag;
}

/** Pose poseId's event tint colour. */
GXColor animPoseGetMaterialEvtColor(s32 poseId) {
    AnimationPose* pose = &wp->poses[poseId];
    return pose->materialColor;
}

// FAKE: t3 = t * t2 through an inline so t3 is an inline return temp (numbered above the LICM temp of t2),
// giving the target FPR order (t3 f7, t2 f8). Behaviour-identical.
static inline f32 apmMul(f32 a, f32 b) {
    return a * b;
}
#if VERSION <= VERSION_DEMO_JP
/**
 * The demo copies the frame buffers through small inline helpers.
 * Kept: writing the copies out as `if (n != 0) memcpy_as4(...)` changes the demo animPoseMain's registers,
 * and calling the helpers from the later versions' animPoseMain changes theirs.
 */
static inline void apmCopy4(void* src, void* dst, s32 count, s32 size) {
    if (count != 0)
        memcpy_as4(dst, src, count * size);
}

/** Copies count bytes of a frame buffer when there are any (demo animPoseMain helper). */
static inline void apmCopy(void* src, void* dst, s32 count) {
    if (count != 0)
        memcpy(dst, src, count);
}

/**
 * Copies count elements of size bytes from src to dst, 4 bytes at a time,
 * when there are any (demo animPoseMain helper).
 */
static inline void apmCopyTo(void* dst, void* src, s32 count, s32 size) {
    if (count != 0)
        memcpy_as4(dst, src, count * size);
}

/** the demo converts the s8 deltas with plain casts (no fast-cast setup) and walks the keyframes and deltas by index */
void animPoseMain(s32 poseId) {
    s32 frame;
    s32 nA;
    s32 nB;
    s32 nD;
    s32 nextFrame;
    s32 k;
    AnimKeyframe* kf;
    s32 i;
    s32 j;
    s32 n;
    AnimationPoseData* file;
    AnimData* anim;
    AnimationPose* poses;
    u8* grpB;
    u8* grpA;
    u8* q;
    f32 key;
    u8* v;
    u8* d;
    AnimTexDelta* td;
    AnimationPose* pose;
    s32 loop;
    s32 cnt;
    s32 b;
    s32 nC;
    s32 nE;
    f32 t;
    f32 f;
    f32 cur;
    f32 start;
    f32 len;
    f32 tm;
    f32 dt;
    f32 s;
    f32 t2;
    f32 t3;
    s64 ms;
    s32 paperId;

    poses = wp->poses;
    pose = &poses[poseId];
    file = animPoseGetBaseData(pose);
    anim = file->anims[pose->animId].data;
    if ((s32)wp->useFloatScratch != 0) {
        grpA = (u8*)wp->vtxArrayPos;
        grpB = (u8*)wp->vtxArrayNrm;
    } else {
        grpA = (u8*)pose->vtxArrayPos;
        grpB = (u8*)pose->vtxArrayNrm;
    }
    paperId = pose->paperId;
    if (paperId != -1 && !(animPoseGetAnimPosePtr(paperId)->typeFlags & ANIM_POSE_TYPE_SHARED_PAPER)) {
        animPoseMain(paperId);
    }
    if (anim == NULL)
        return;
    loop = *(s32*)anim->loopInfo;
    if (pose->type == 0) {
        ms = OSTicksToMilliseconds(gp->renderFieldTime);
    } else {
        ms = OSTicksToMilliseconds(gp->renderTime);
    }
    tm = (f32)(u64)(ms - pose->localTime);
    pose->rawFrame = 60.0f * tm / 1000.0f;
    pose->rawFrame *= pose->localTimeRate;
    cur = pose->rawFrame;
    f = anim->loopInfo[2];
    start = anim->loopInfo[1];
    len = f - start;
    if (0.0f == len) {
        pose->loopTime = cur - start;
    } else if (loop != 0) {
        tm = cur - start;
        if (tm < 0.0f) {
            pose->loopTime = 0.0f;
        } else {
            pose->loopTime = tm / len;
            start = cur - (f32)(s32)pose->loopTime * len;
        }
    } else if (cur < start) {
        pose->loopTime = 0.0f;
    } else if (cur > f) {
        pose->loopTime = (cur - start) / len;
        start = f;
    } else {
        pose->loopTime = (cur - start) / len;
        start = cur;
    }
    pose->localFrame = start;
    key = pose->localFrame;
    cnt = anim->keyframeCount;
    q = (u8*)anim->keyframes;
    for (i = 0; i < cnt; q += 0x2c, i++) {
        if (*(f32*)q > key)
            break;
    }
    pose->keyframeIdx = i - 1;
    pose->nextKeyframeIdx = pose->keyframeIdx + 1;
    key = pose->localFrame;
    q = (u8*)anim->valueKeys;
    cnt = anim->valueKeyCount;
    for (i = 0; i < cnt; q += 8, i++) {
        if (*(f32*)q > key)
            break;
    }
    pose->valueKeyIdx = i - 1;
    pose->nextValueKeyIdx = pose->valueKeyIdx + 1;
    if (loop == 0) {
        if (pose->nextKeyframeIdx >= anim->keyframeCount)
            pose->nextKeyframeIdx = pose->keyframeIdx;
        if (pose->nextValueKeyIdx >= anim->valueKeyCount)
            pose->nextValueKeyIdx = pose->valueKeyIdx;
    }
    pose->curKeyValue = anim->valueKeys[pose->valueKeyIdx].value;
    start = anim->keyframes[pose->keyframeIdx].time;
    tm = pose->localFrame - start;
    if (loop != 0) {
        if (pose->nextKeyframeIdx >= anim->keyframeCount) {
            pose->nextKeyframeIdx = 0;
            len = anim->loopInfo[2] - anim->keyframes[pose->keyframeIdx].time;
        } else {
            len = anim->keyframes[pose->nextKeyframeIdx].time - start;
        }
    } else {
        len = anim->keyframes[pose->nextKeyframeIdx].time - start;
    }
    if (0.0f == len) {
        pose->keyframeBlend = 0.0f;
    } else {
        pose->keyframeBlend = tm / len;
    }
    frame = pose->keyframeIdx;
    nextFrame = pose->nextKeyframeIdx;
    t = pose->keyframeBlend;
    nA = file->bufferPosNum;
    nB = file->bufferNrmNum;
    nC = file->bufferVisibilityNum;
    nD = file->bufferNodeNum;
    nE = file->bufferTexAnimNum;
    if (pose->lastFrameZero != frame) {
        if (pose->lastFrameZero == -1 || pose->lastFrameZero > frame) {
            apmCopy4((u8*)file->bufferVtxPos, (u8*)pose->bufferVtxPos, nA, sizeof(Vec));
            apmCopy4((u8*)file->nrmVtxBuffer, (u8*)pose->bufferVtxNrm, nB, sizeof(Vec));
            apmCopy(file->groupVisibility, pose->bufferGroupVisibility, nC);
            apmCopy4((u8*)file->nodeData, (u8*)pose->bufferNode, nD, 4);
            apmCopy4((u8*)file->texAnimEntries, (u8*)pose->bufferTexAnimEntries, nE, sizeof(AnimTexMtx));
            if (pose->lastFrameZero == -1)
                pose->lastFrameZero = 0;
            s = 0.0625f;
            for (k = 0; k <= frame; k++) {
                kf = &anim->keyframes[k];
                {
                    u8* delta;
                    u8* pos;
                    pos = (u8*)pose->bufferVtxPos;
                    delta = anim->vtxPosDeltas + kf->vtxPosStart * 4;
                    n = kf->vtxPosCount;
                    for (j = 0; j < n; j++, delta += 4) {
                        pos += delta[0] * sizeof(Vec);
                        ((Vec*)pos)->x += s * (f32)(s8)delta[1];
                        ((Vec*)pos)->y += s * (f32)(s8)delta[2];
                        ((Vec*)pos)->z += s * (f32)(s8)delta[3];
                    }
                }
                {
                    u8* delta;
                    u8* nrm;
                    nrm = (u8*)pose->bufferVtxNrm;
                    delta = anim->vtxNrmDeltas + kf->vtxNrmStart * 4;
                    n = kf->vtxNrmCount;
                    for (j = 0; j < n; j++, delta += 4) {
                        nrm += delta[0] * sizeof(Vec);
                        ((Vec*)nrm)->x += s * (f32)(s8)delta[1];
                        ((Vec*)nrm)->y += s * (f32)(s8)delta[2];
                        ((Vec*)nrm)->z += s * (f32)(s8)delta[3];
                    }
                }
                {
                    u8* delta;
                    u8* vis;
                    vis = (u8*)pose->bufferGroupVisibility;
                    delta = anim->visDeltas + kf->visStart * 2;
                    n = kf->visCount;
                    for (j = 0; j < n; j++, delta += 2) {
                        vis += delta[0];
                        vis[0] += delta[1];
                    }
                }
                {
                    u8* delta;
                    u8* node;
                    node = (u8*)pose->bufferNode;
                    delta = anim->nodeDeltas + kf->nodeStart * 4;
                    n = kf->nodeCount;
                    for (j = 0; j < n; j++, delta += 4) {
                        node += delta[0] * 4;
                        *(f32*)node += s * (f32)(s8)delta[1];
                    }
                }
                {
                    u8* tex;
                    tex = (u8*)pose->bufferTexAnimEntries;
                    td = &anim->texDeltas[kf->texStart];
                    n = kf->texCount;
                    for (j = 0; j < n; j++, td++) {
                        tex += td->step * sizeof(AnimTexMtx);
                        tex[0] = tex[0] + td->bindAdd;
                        ((AnimTexMtx*)tex)->transS += td->transS;
                        ((AnimTexMtx*)tex)->transT += td->transT;
                    }
                }
            }
        } else if (pose->lastFrameZero < frame) {
            s = 0.0625f;
            for (k = pose->lastFrameZero + 1; k <= frame; k++) {
                kf = &anim->keyframes[k];
                {
                    u8* delta;
                    u8* pos;
                    pos = (u8*)pose->bufferVtxPos;
                    delta = anim->vtxPosDeltas + kf->vtxPosStart * 4;
                    n = kf->vtxPosCount;
                    for (j = 0; j < n; j++, delta += 4) {
                        pos += delta[0] * sizeof(Vec);
                        ((Vec*)pos)->x += s * (f32)(s8)delta[1];
                        ((Vec*)pos)->y += s * (f32)(s8)delta[2];
                        ((Vec*)pos)->z += s * (f32)(s8)delta[3];
                    }
                }
                {
                    u8* delta;
                    u8* nrm;
                    nrm = (u8*)pose->bufferVtxNrm;
                    delta = anim->vtxNrmDeltas + kf->vtxNrmStart * 4;
                    n = kf->vtxNrmCount;
                    for (j = 0; j < n; j++, delta += 4) {
                        nrm += delta[0] * sizeof(Vec);
                        ((Vec*)nrm)->x += s * (f32)(s8)delta[1];
                        ((Vec*)nrm)->y += s * (f32)(s8)delta[2];
                        ((Vec*)nrm)->z += s * (f32)(s8)delta[3];
                    }
                }
                {
                    u8* delta;
                    u8* vis;
                    vis = (u8*)pose->bufferGroupVisibility;
                    delta = anim->visDeltas + kf->visStart * 2;
                    n = kf->visCount;
                    for (j = 0; j < n; j++, delta += 2) {
                        vis += delta[0];
                        vis[0] += delta[1];
                    }
                }
                {
                    u8* delta;
                    u8* node;
                    node = (u8*)pose->bufferNode;
                    delta = anim->nodeDeltas + kf->nodeStart * 4;
                    n = kf->nodeCount;
                    for (j = 0; j < n; j++, delta += 4) {
                        node += delta[0] * 4;
                        *(f32*)node += s * (f32)(s8)delta[1];
                    }
                }
                {
                    u8* tex;
                    tex = (u8*)pose->bufferTexAnimEntries;
                    td = &anim->texDeltas[kf->texStart];
                    n = kf->texCount;
                    for (j = 0; j < n; j++, td++) {
                        tex += td->step * sizeof(AnimTexMtx);
                        tex[0] = tex[0] + td->bindAdd;
                        ((AnimTexMtx*)tex)->transS += td->transS;
                        ((AnimTexMtx*)tex)->transT += td->transT;
                    }
                }
            }
        }
    } else {
        if (pose->lastFrameTime > t)
            pose->lastFrameTime = 0.0f;
    }
    if (frame == nextFrame) {
        apmCopyTo(grpA, (u8*)pose->bufferVtxPos, nA, sizeof(Vec));
        apmCopyTo(grpB, (u8*)pose->bufferVtxNrm, nB, sizeof(Vec));
        apmCopyTo((u8*)pose->nodes, (u8*)pose->bufferNode, nD, 4);
    } else if (frame <= nextFrame) {
        kf = &anim->keyframes[nextFrame];
        s = 0.0625f * t;
        d = anim->vtxPosDeltas + kf->vtxPosStart * 4;
        v = (u8*)pose->bufferVtxPos;
        n = kf->vtxPosCount;
        apmCopyTo(grpA, v, nA, sizeof(Vec));
        v = grpA;
        for (j = 0; j < n; j++, d += 4) {
            v += d[0] * sizeof(Vec);
            ((Vec*)v)->x += (f32)(s8)d[1] * s;
            ((Vec*)v)->y += (f32)(s8)d[2] * s;
            ((Vec*)v)->z += (f32)(s8)d[3] * s;
        }
        d = anim->vtxNrmDeltas + kf->vtxNrmStart * 4;
        v = (u8*)pose->bufferVtxNrm;
        n = kf->vtxNrmCount;
        apmCopyTo(grpB, v, nB, sizeof(Vec));
        v = grpB;
        for (j = 0; j < n; j++, d += 4) {
            v += d[0] * sizeof(Vec);
            ((Vec*)v)->x += (f32)(s8)d[1] * s;
            ((Vec*)v)->y += (f32)(s8)d[2] * s;
            ((Vec*)v)->z += (f32)(s8)d[3] * s;
        }
        d = anim->nodeDeltas + kf->nodeStart * 4;
        v = (u8*)pose->bufferNode;
        dt = anim->keyframes[nextFrame].time - anim->keyframes[frame].time;
        n = kf->nodeCount;
        apmCopyTo((u8*)pose->nodes, v, nD, 4);
        v = (u8*)pose->nodes;
        for (j = 0; j < n; j++, d += 4) {
            b = (s8)d[3];
            v += d[0] * 4;
            if (b < 0x59 && b > -0x59) {
                f32 hb;

                t2 = t * t;
                t3 = apmMul(t, t2);
                hb = -2.0f * t3 + 3.0f * t2;
                *(f32*)v = *(f32*)v + ((t + (t3 - 2.0f * t2)) * (dt * tanfTbl[(s8)d[2] + 0x59]) +
                                       hb * (0.0625f * (f32)(s8)d[1]) +
                                       (t3 - t2) * (dt * tanfTbl[b + 0x59]));
            }
        }
    }
    pose->lastFrameZero = frame;
    pose->lastFrameTime = t;
    if (pose->flags & ANIM_POSE_FLAG_PERA) {
        CameraEntry* cam = camGetPtr(CAMERA_3D);
        f = 57.29579f * (f32)atan2(-(cam->cameraAt.x - cam->cameraPos.x), -(cam->cameraAt.z - cam->cameraPos.z));
        while (f < -360.0f)
            f += 360.0f;
        while (f >= 360.0f)
            f -= 360.0f;
        if (f < 0.0f)
            f += 360.0f;
        f -= pose->rotationY;
        while (f < -360.0f)
            f += 360.0f;
        while (f >= 360.0f)
            f -= 360.0f;
        if ((f > 90.0f && f <= 270.0f) || (f < -90.0f && f >= -270.0f)) {
            pose->scaleZFlip = -1.0f;
        } else {
            pose->scaleZFlip = 1.0f;
        }
    }
}
#else
#ifdef TARGET_PORT
// animprejob (port3ds/include/port3ds/gamepar.h, docs/PORT_3DS_GAMEPAR.md step 6). At the window's start the poses
// the previous window evaluated are evaluated again early, in place, on job worker 0 (one ring job), each with a
// backup of what it writes. The game's own animPoseMain call then reuses the result when the inputs (the key) are
// the ones the worker used; any other access to the pose through the driver first undoes the early run (settle:
// wait for it, restore the backup), and so does the window's end for a pose the game did not evaluate. The pose
// state the game sees is the state the original order of calls gives. Not taken: poses with a paper overlay
// (the recursive call), shared paper poses and calls with the float scratch on (wp->vtxArrayPos is shared).
// The worker skips OSInitFastCast (GQR5 is game-thread state: hitdrv and effdrv scale it); a hit sets it as the
// call would. Hardware fit: the key is ~100 bytes compared once per call; the job is one ring submit per window;
// a slot's state is one word (atomics, no system call); backups are sequential copies on the worker.

#define APJ_MAX 64

typedef struct {
    const void* data; // the pose's file data and animation
    const void* anim;
    OSTime renderFieldTime;
    OSTime renderTime;
    OSTime localTime;
    u32 flags;
    s32 typeFlags, type, fileId, animId, paperId;
    f32 localTimeRate, rotationY;
    f32 cam[4]; // CAMERA_3D at.x, at.z, pos.x, pos.z (the paper turn)
    void* bufs[10];
} PortAnimKey;

enum { APJ_FREE, APJ_PENDING, APJ_RUNNING, APJ_DONE, APJ_CANCELLED, APJ_SETTLED };

#define APJ_SCAL_OFF offsetof(AnimationPose, rawFrame)
#define APJ_SCAL_LEN (offsetof(AnimationPose, lastFrameTime) + sizeof(f32) - APJ_SCAL_OFF) // rawFrame .. lastFrameTime
#define APJ_SAVED_ACCUM 1u
#define APJ_SAVED_OUT 2u

typedef struct PortAnimSlot {
    PortAnimKey key;
    s32 poseId;
    u32 state; // APJ_* (atomic)
    u32 saved; // APJ_SAVED_*
    s32 nA, nB, nC, nD, nE;
    u8* bk;    // accum (bufferVtxPos, bufferVtxNrm, bufferGroupVisibility, bufferNode, bufferTexAnimEntries), then outputs
    u8* bkOut;
    Vec* outPos; // the output arrays the call wrote (the pose's own: the float scratch is never on in a job)
    Vec* outNrm;
    s32 postLfz;
    f32 postLft;
    u8 scal[APJ_SCAL_LEN];
    f32 scaleZFlip, loopTime;
    s32 curKeyValue;
} PortAnimSlot;

static int s_apj = -1;     // animprejob: 0 off, 1 on, 2 on + each hit compared with the call run again
static int s_apj_win;      // animprewin: 0 the window is camDraw, 1 from marioStMain to the end of camDraw
static int s_apj_open;     // a window is open: calls are recorded for the next one
static PortAnimSlot s_apj_slots[APJ_MAX];
static u32 s_apj_n;
static PlatJob s_apj_job;
static u8* s_apj_slot_of;  // per pose: slot + 1, 0 none (this window)
static u32* s_apj_stamp;   // per pose: the window that recorded it
static u32 s_apj_gen = 1;
static s16 s_apj_rec[APJ_MAX];
static u32 s_apj_rec_n;
static u8* s_apj_arena;
static u32 s_apj_arena_cap;
static u8* s_apj_vbuf;     // animprejob=2: the worker's result while the call runs again
static u32 s_apj_vbuf_cap;
static struct {
    u32 vskip, calls, windows, submitted, hits, keymiss, settled, unused, cancelled, late, waits, compared, mismatches, skipped;
    u64 wait_ticks;
} s_apj_stats;
static u32 s_apj_logged;
static u32 s_apj_why[16]; // key miss reasons: PortAnimKey fields in order, 14 = post lastFrame, 15 = useFloatScratch


static inline u32 apjSize4(u32 n) {
    return (n + 3u) & ~3u;
}

static void portAnimPoseMainBody(s32 poseId, PortAnimSlot* port_slot);
void portAnimDcReport(u32 frame);

/* ---- Cache-miss restructure of animPoseMain ----
 * Per call a pose reads its keyframe/delta tables and the base buffers (pose->bufferVtxPos/Nrm/Node, per pose, read
 * only between keyframes) and overwrites its output arrays (grpA/grpB/pose->nodes, written whole every frame). On the
 * ARM11 (L1 D 16 KB 4-way 32 B lines, L2 2 MB about 27 cycles, FCRAM about 168) each 32 B line of those streams is an
 * L1 miss, and the delta lists, the keyframe scans and the target vertices of the deltas are more.
 * The streams are prefetched (PLD 64 B ahead), and the blend step (frame < next frame) is fused: the base array is
 * copied in runs up to each delta's target vertex and the delta is added at once, so the target line is still in L1
 * from the copy (the original copies the whole array, then walks the deltas); the copies and the delta walks prefetch
 * the source, the destination, the delta stream and the next delta's target line. The output is incremental (animinc
 * below). The float operations and their order are the original ones: results are bit identical.
 * animdcstat=1 (Debug mode): a census of what each call touches, logged every 120 frames as [ANIMDC]. */
static int s_animdc_stat = -1;
#define ADC_DIST 64u

#define ADC_PF(d, e, v, sz)                                                  \
    do {                                                                     \
        __builtin_prefetch((d) + dist);                                      \
        if ((d) + 4 < (e))                                                   \
            __builtin_prefetch((v) + (u32)(d)[4] * (u32)(sz));               \
    } while (0)
#define ADC_PFK(q, i, cnt, stride)                                           \
    do {                                                                     \
        if ((i) + 3 < (cnt))                                                 \
            __builtin_prefetch((q) + 3 * (stride));                          \
    } while (0)
#define ADC_GP_BEGIN(id) (port_gp_on > 0 && port_slot == NULL ? port_gp_begin(GP_L2 + (id), 3) : 0)
#define ADC_GP_END(h)    do { if (h) port_gp_end(); } while (0)

/* census (game thread calls only) */
static struct {
    u64 calls, same, blend, adv, reset, advkf, sA, sB, sD, bA, bB, bD, scanK, scanV;
} s_adc_c;

/* prefetch cursors of one fused copy (source and destination, line aligned) */
typedef struct {
    const u8 *s, *d;       /* next line to prefetch */
    const u8 *sEnd, *dEnd; /* end of the arrays */
    const u8 *sBase, *dBase;
    u32 dist;
} AdcPf;

static inline void adcPfInit(AdcPf* p, const u8* src, u8* dst, u32 bytes, u32 dist) {
    p->sBase = src;
    p->dBase = dst;
    p->s = (const u8*)((uintptr_t)src & ~31u);
    p->d = (const u8*)((uintptr_t)dst & ~31u);
    p->sEnd = src + bytes;
    p->dEnd = dst + bytes;
    p->dist = dist;
}

/* prefetch the lines up to `off` bytes (from the base) plus the distance */
static inline void adcPfTo(AdcPf* p, u32 off) {
    const u8* ls = p->sBase + off + p->dist;
    const u8* ld = p->dBase + off + p->dist;
    if (ls > p->sEnd)
        ls = p->sEnd;
    if (ld > p->dEnd)
        ld = p->dEnd;
    while (p->s < ls) {
        __builtin_prefetch(p->s);
        p->s += 32;
    }
    while (p->d < ld) {
        __builtin_prefetch(p->d);
        p->d += 32;
    }
}

/* copy words [from, to) bytes of src to dst (both multiples of 4); 8 words per pass */
static inline void adcCopyRange(AdcPf* p, u8* dst, const u8* src, u32 from, u32 to) {
    u32* dd = (u32*)(dst + from);
    const u32* ss = (const u32*)(src + from);
    u32 n = (to - from) >> 2;
    adcPfTo(p, to);
    while (n >= 8) {
        const u32 a0 = ss[0], a1 = ss[1], a2 = ss[2], a3 = ss[3], a4 = ss[4], a5 = ss[5], a6 = ss[6], a7 = ss[7];
        dd[0] = a0;
        dd[1] = a1;
        dd[2] = a2;
        dd[3] = a3;
        dd[4] = a4;
        dd[5] = a5;
        dd[6] = a6;
        dd[7] = a7;
        dd += 8;
        ss += 8;
        n -= 8;
    }
    while (n--) {
        *dd++ = *ss++;
    }
}

/* plain copy with prefetch (the memcpy_as4 replacement) */
static inline void adcCopy(u8* dst, const u8* src, u32 bytes, u32 dist) {
    AdcPf p;
    adcPfInit(&p, src, dst, bytes, dist);
    adcCopyRange(&p, dst, src, 0, bytes & ~3u);
}

/* grpA/grpB blend: dst = src (nvtx vertices) with the next keyframe's deltas added (x * s, the original order) */
static void adcBlendVec(u8* dst, const u8* src, u32 nvtx, const u8* d, const u8* e, f32 s, u32 dist) {
    const u32 total = nvtx * sizeof(Vec);
    u32 done = 0; /* bytes copied */
    u32 pos = 0;  /* byte offset of the delta's target vertex */
    AdcPf pf;
    adcPfInit(&pf, src, dst, total, dist);
    adcPfTo(&pf, 0);
    for (; d < e; d += 4) {
        u8* v;
        f32 x, y, z;
        u32 upto;
        pos += d[0] * sizeof(Vec);
        v = dst + pos;
        upto = pos + sizeof(Vec);
        if (upto > total)
            upto = total;
        if (upto > done) {
            adcCopyRange(&pf, dst, src, done, upto);
            done = upto;
        }
        if (d + 4 < e) {
            __builtin_prefetch(d + dist);
            __builtin_prefetch(dst + pos + (u32)d[4] * sizeof(Vec));
        }
        x = __OSs8tof32((s8*)(d + 1));
        y = __OSs8tof32((s8*)(d + 2));
        z = __OSs8tof32((s8*)(d + 3));
        ((Vec*)v)->x += x * s;
        ((Vec*)v)->y += y * s;
        ((Vec*)v)->z += z * s;
    }
    if (done < total) {
        adcCopyRange(&pf, dst, src, done, total);
    }
}

/* nodes blend: dst = src (nwords floats) plus the Hermite deltas of the next keyframe (the original expressions) */
static void adcBlendNode(u8* dst, const u8* src, u32 nwords, const u8* d, const u8* e, f32 t, f32 dt, u32 dist) {
    const u32 total = nwords * 4;
    u32 done = 0;
    u32 pos = 0;
    AdcPf pf;
    adcPfInit(&pf, src, dst, total, dist);
    adcPfTo(&pf, 0);
    for (; d < e; d += 4) {
        s32 b = (s8)d[3];
        u8* node;
        u32 upto;
        pos += d[0] * 4;
        node = dst + pos;
        upto = pos + 4;
        if (upto > total)
            upto = total;
        if (upto > done) {
            adcCopyRange(&pf, dst, src, done, upto);
            done = upto;
        }
        if (b < 0x59 && b > -0x59) {
            f32 h, x, t2, t3;
            x = __OSs8tof32((s8*)(d + 1));
            t2 = t * t;
            t3 = t * t2;
            h = -2.0f * t3 + 3.0f * t2;
            *(f32*)node = *(f32*)node + ((t + (t3 - 2.0f * t2)) * (dt * tanfTbl[(s8)d[2] + 0x59]) +
                                         h * (0.0625f * x) +
                                         (t3 - t2) * (dt * tanfTbl[b + 0x59]));
        }
    }
    if (done < total) {
        adcCopyRange(&pf, dst, src, done, total);
    }
}

void portAnimDcReport(u32 frame) {
    static u32 s_last_calls;
    if (s_animdc_stat <= 0 || frame % 120 != 0 || s_adc_c.calls == s_last_calls) {
        return;
    }
    s_last_calls = (u32)s_adc_c.calls;
    {
        const u64 c = s_adc_c.calls ? s_adc_c.calls : 1;
        const u64 bl = s_adc_c.blend ? s_adc_c.blend : 1;
        const u64 bytes = (s_adc_c.sA * 12 + s_adc_c.sB * 12 + s_adc_c.sD * 4) / c;
        PLOG_I("[ANIMDC] frame %lu: %lu calls (%lu same-keyframe copy, %lu blend, %lu keyframe-advance of which %lu reset); "
               "per call mean pos %lu nrm %lu nodewords %lu; blend deltas mean pos %lu nrm %lu node %lu (over blend calls); "
               "scan keyframes %lu valuekeys %lu per call",
               (unsigned long)frame, (unsigned long)s_adc_c.calls, (unsigned long)s_adc_c.same, (unsigned long)s_adc_c.blend,
               (unsigned long)s_adc_c.adv, (unsigned long)s_adc_c.reset, (unsigned long)(s_adc_c.sA / c),
               (unsigned long)(s_adc_c.sB / c), (unsigned long)(s_adc_c.sD / c), (unsigned long)(s_adc_c.bA / bl),
               (unsigned long)(s_adc_c.bB / bl), (unsigned long)(s_adc_c.bD / bl), (unsigned long)(s_adc_c.scanK / c),
               (unsigned long)(s_adc_c.scanV / c));
        PLOG_I("[ANIMDC] keyframes applied by advances %lu; output bytes per call %lu (pos+nrm+node), 32 B lines per call %lu",
               (unsigned long)s_adc_c.advkf, (unsigned long)bytes, (unsigned long)(bytes / 32));
    }
}

/* ---- Incremental output of animPoseMain ----
 * The output arrays of a pose (grpA = pose->vtxArrayPos, grpB = pose->vtxArrayNrm, pose->nodes) are written whole every
 * call by the original code: a copy of the base arrays plus the sparse deltas of the next keyframe. The base arrays only
 * change when the pose's keyframe advances, so between advances the output is "base + deltas(next keyframe)": only
 * the vertices of the previous call's delta list differ from base. Per pose this keeps what the arrays hold:
 *   valid  the arrays are a known function of (base buffers, anim, kind, prevNext)
 *   kind 1 the arrays equal base;  kind 2 they equal base + the deltas of keyframe prevNext (blend of the last call)
 * A call with valid state restores the vertices of the previous delta list from base (kind 2) and applies its own
 * deltas in place; a copy-only call after a copy-only call does nothing. The same float operations on the same values
 * as the full copy: bit identical. Invalid (full copy, state rebuilt): first call, keyframe advance (base changed),
 * float scratch call (grpA is the shared scratch), a job run of the pose (animprejob writes the arrays and restores
 * a backup), buffer pointer or animation change. */
typedef struct {
    const void* anim;
    u8 *grpA, *grpB, *nodes, *bp, *bn, *bd;
    s32 nA, nB, nD, prevNext;
    u8 valid, kind;
} AincState;
static AincState* s_ainc;
static s32 s_ainc_n;

static AincState* aincGet(s32 poseId) {
    if (s_ainc == NULL) {
        s_ainc = (AincState*)calloc((u32)wp->totalPoses, sizeof(AincState));
        s_ainc_n = s_ainc != NULL ? wp->totalPoses : 0;
    }
    return poseId >= 0 && poseId < s_ainc_n ? &s_ainc[poseId] : NULL;
}

static inline void aincInval(AincState* st) {
    st->valid = 0;
}

/* a job (worker thread) runs the pose: it writes the arrays and restores a backup afterwards */
static inline void aincInvalJob(s32 poseId) {
    if (s_ainc != NULL && poseId >= 0 && poseId < s_ainc_n) {
        aincInval(&s_ainc[poseId]);
    }
}

static int aincUsable(AincState* st, const void* anim, u8* grpA, u8* grpB, u8* nodes, const u8* bp, const u8* bn,
                      const u8* bd, s32 nA, s32 nB, s32 nD) {
    if (!st->valid) {
        return 0;
    }
    if (st->anim != anim || st->grpA != grpA || st->grpB != grpB || st->nodes != nodes || st->bp != bp || st->bn != bn ||
        st->bd != bd || st->nA != nA || st->nB != nB || st->nD != nD) {
        return 0;
    }
    return 1;
}

static void aincSetFull(AincState* st, const void* anim, u8* grpA, u8* grpB, u8* nodes, const u8* bp, const u8* bn,
                        const u8* bd, s32 nA, s32 nB, s32 nD, s32 frame, s32 nextFrame) {
    st->anim = anim;
    st->grpA = grpA;
    st->grpB = grpB;
    st->nodes = nodes;
    st->bp = (u8*)bp;
    st->bn = (u8*)bn;
    st->bd = (u8*)bd;
    st->nA = nA;
    st->nB = nB;
    st->nD = nD;
    st->valid = 1;
    st->kind = frame == nextFrame ? 1 : 2;
    st->prevNext = nextFrame;
}

/* dst vertices named by the delta list d..e := src (base) */
static u32 aincRestoreVec(u8* dst, const u8* src, u32 nvtx, const u8* d, const u8* e) {
    const u32 total = nvtx * sizeof(Vec);
    u32 pos = 0, n = 0;
    for (; d < e; d += 4, n++) {
        pos += d[0] * sizeof(Vec);
        if (d + 4 < e) {
            __builtin_prefetch(dst + pos + (u32)d[4] * sizeof(Vec));
            __builtin_prefetch(src + pos + (u32)d[4] * sizeof(Vec));
        }
        if (pos + sizeof(Vec) <= total) {
            u32* o = (u32*)(dst + pos);
            const u32* s = (const u32*)(src + pos);
            const u32 a = s[0], b = s[1], c = s[2];
            o[0] = a;
            o[1] = b;
            o[2] = c;
        }
    }
    return n;
}

static u32 aincRestoreNode(u8* dst, const u8* src, u32 nwords, const u8* d, const u8* e) {
    u32 pos = 0, n = 0;
    for (; d < e; d += 4, n++) {
        pos += d[0] * 4;
        if (pos + 4 <= nwords * 4) {
            *(u32*)(dst + pos) = *(const u32*)(src + pos);
        }
    }
    return n;
}

/* the original blend expressions, in place (dst already equals base) */
static u32 aincApplyVec(u8* dst, const u8* d, const u8* e, f32 s) {
    u8* v = dst;
    u32 n = 0;
    for (; d < e; d += 4, n++) {
        f32 x, y, z;
        v += d[0] * sizeof(Vec);
        x = __OSs8tof32((s8*)(d + 1));
        y = __OSs8tof32((s8*)(d + 2));
        z = __OSs8tof32((s8*)(d + 3));
        ((Vec*)v)->x += x * s;
        ((Vec*)v)->y += y * s;
        ((Vec*)v)->z += z * s;
    }
    return n;
}

static u32 aincApplyNode(u8* dst, const u8* d, const u8* e, f32 t, f32 dt) {
    u8* node = dst;
    u32 n = 0;
    for (; d < e; d += 4, n++) {
        s32 b = (s8)d[3];
        node += d[0] * 4;
        if (b < 0x59 && b > -0x59) {
            f32 h, x, t2, t3;
            x = __OSs8tof32((s8*)(d + 1));
            t2 = t * t;
            t3 = apmMul(t, t2);
            h = -2.0f * t3 + 3.0f * t2;
            *(f32*)node = *(f32*)node + ((t + (t3 - 2.0f * t2)) * (dt * tanfTbl[(s8)d[2] + 0x59]) + h * (0.0625f * x) +
                                         (t3 - t2) * (dt * tanfTbl[b + 0x59]));
        }
    }
    return n;
}

#define AINC_POS(k) (anim->vtxPosDeltas + (k)->vtxPosStart * 4), (anim->vtxPosDeltas + (k)->vtxPosStart * 4 + (k)->vtxPosCount * 4)
#define AINC_NRM(k) (anim->vtxNrmDeltas + (k)->vtxNrmStart * 4), (anim->vtxNrmDeltas + (k)->vtxNrmStart * 4 + (k)->vtxNrmCount * 4)
#define AINC_NOD(k) (anim->nodeDeltas + (k)->nodeStart * 4), (anim->nodeDeltas + (k)->nodeStart * 4 + (k)->nodeCount * 4)

/* the incremental call: the arrays hold base (kind 1) or base + deltas(prevNext) (kind 2) */
static void aincRun(AincState* st, AnimData* anim, s32 frame, s32 nextFrame, f32 t, u8* grpA, u8* grpB, u8* nodes,
                    const u8* bp, const u8* bn, const u8* bd, s32 nA, s32 nB, s32 nD) {
    if (st->kind == 2) {
        const AnimKeyframe* pk = &anim->keyframes[st->prevNext];
        aincRestoreVec(grpA, bp, (u32)nA, AINC_POS(pk));
        aincRestoreVec(grpB, bn, (u32)nB, AINC_NRM(pk));
        aincRestoreNode(nodes, bd, (u32)nD, AINC_NOD(pk));
        st->kind = 1;
    }
    if (frame == nextFrame) {
        return;
    }
    {
        const AnimKeyframe* nk = &anim->keyframes[nextFrame];
        const f32 s = 0.0625f * t;
        const f32 dt = anim->keyframes[nextFrame].time - anim->keyframes[frame].time;
        aincApplyVec(grpA, AINC_POS(nk), s);
        aincApplyVec(grpB, AINC_NRM(nk), s);
        aincApplyNode(nodes, AINC_NOD(nk), t, dt);
        st->kind = 2;
        st->prevNext = nextFrame;
    }
}

static void portAnimPreKey(PortAnimKey* k, const AnimationPose* pose) {
    const AnimationPoseData* file = animPoseGetBaseData(pose);
    const CameraEntry* cam = camGetPtr(CAMERA_3D);
    memset(k, 0, sizeof(*k));
    k->data = file;
    k->anim = file->anims[pose->animId].data;
    k->renderFieldTime = gp->renderFieldTime;
    k->renderTime = gp->renderTime;
    k->localTime = pose->localTime;
    k->flags = pose->flags;
    k->typeFlags = pose->typeFlags;
    k->type = pose->type;
    k->fileId = pose->fileId;
    k->animId = pose->animId;
    k->paperId = pose->paperId;
    k->localTimeRate = pose->localTimeRate;
    k->rotationY = pose->rotationY;
    k->cam[0] = cam->cameraAt.x;
    k->cam[1] = cam->cameraAt.z;
    k->cam[2] = cam->cameraPos.x;
    k->cam[3] = cam->cameraPos.z;
    k->bufs[0] = pose->bufferVtxPos;
    k->bufs[1] = pose->vtxArrayPos;
    k->bufs[2] = pose->bufferVtxNrm;
    k->bufs[3] = pose->vtxArrayNrm;
    k->bufs[4] = pose->bufferGroupVisibility;
    k->bufs[5] = pose->groupVisibility;
    k->bufs[6] = pose->bufferNode;
    k->bufs[7] = pose->nodes;
    k->bufs[8] = pose->bufferTexAnimEntries;
    k->bufs[9] = pose->texAnimEntries;
}

// Called by the body in a job: before the keyframe accumulation writes the pose's buffers.
static void portAnimPreSaveAccum(PortAnimSlot* s, const AnimationPose* pose) {
    u8* d = s->bk;
    memcpy(d, pose->bufferVtxPos, (u32)s->nA * sizeof(Vec));
    d += (u32)s->nA * sizeof(Vec);
    memcpy(d, pose->bufferVtxNrm, (u32)s->nB * sizeof(Vec));
    d += (u32)s->nB * sizeof(Vec);
    memcpy(d, pose->bufferGroupVisibility, (u32)s->nC);
    d += apjSize4((u32)s->nC);
    memcpy(d, pose->bufferNode, (u32)s->nD * 4u);
    d += (u32)s->nD * 4u;
    memcpy(d, pose->bufferTexAnimEntries, (u32)s->nE * sizeof(AnimTexMtx));
    s->saved |= APJ_SAVED_ACCUM;
}

// Called by the body in a job: before the output arrays are written.
static void portAnimPreSaveOut(PortAnimSlot* s, const AnimationPose* pose, const u8* grpA, const u8* grpB) {
    u8* d = s->bkOut;
    s->outPos = (Vec*)grpA;
    s->outNrm = (Vec*)grpB;
    memcpy(d, grpA, (u32)s->nA * sizeof(Vec));
    d += (u32)s->nA * sizeof(Vec);
    memcpy(d, grpB, (u32)s->nB * sizeof(Vec));
    d += (u32)s->nB * sizeof(Vec);
    memcpy(d, pose->nodes, (u32)s->nD * 4u);
    s->saved |= APJ_SAVED_OUT;
}

static void portAnimPreRestore(PortAnimSlot* s) {
    AnimationPose* pose = &wp->poses[s->poseId];
    memcpy((u8*)pose + APJ_SCAL_OFF, s->scal, APJ_SCAL_LEN);
    pose->scaleZFlip = s->scaleZFlip;
    pose->loopTime = s->loopTime;
    pose->curKeyValue = s->curKeyValue;
    if (s->saved & APJ_SAVED_ACCUM) {
        const u8* d = s->bk;
        memcpy(s->key.bufs[0], d, (u32)s->nA * sizeof(Vec));
        d += (u32)s->nA * sizeof(Vec);
        memcpy(s->key.bufs[2], d, (u32)s->nB * sizeof(Vec));
        d += (u32)s->nB * sizeof(Vec);
        memcpy(s->key.bufs[4], d, (u32)s->nC);
        d += apjSize4((u32)s->nC);
        memcpy(s->key.bufs[6], d, (u32)s->nD * 4u);
        d += (u32)s->nD * 4u;
        memcpy(s->key.bufs[8], d, (u32)s->nE * sizeof(AnimTexMtx));
    }
    if (s->saved & APJ_SAVED_OUT) {
        const u8* d = s->bkOut;
        memcpy(s->outPos, d, (u32)s->nA * sizeof(Vec));
        d += (u32)s->nA * sizeof(Vec);
        memcpy(s->outNrm, d, (u32)s->nB * sizeof(Vec));
        d += (u32)s->nB * sizeof(Vec);
        memcpy(s->key.bufs[7], d, (u32)s->nD * 4u);
    }
}

static void portAnimPreJob(void* arg) {
    (void)arg;
    const u32 n = s_apj_n;
    for (u32 i = 0; i < n; i++) {
        PortAnimSlot* s = &s_apj_slots[i];
        u32 expect = APJ_PENDING;
        if (!__atomic_compare_exchange_n(&s->state, &expect, APJ_RUNNING, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            continue; // the game thread got there first
        }
        AnimationPose* pose = &wp->poses[s->poseId];
        memcpy(s->scal, (const u8*)pose + APJ_SCAL_OFF, APJ_SCAL_LEN);
        s->scaleZFlip = pose->scaleZFlip;
        s->loopTime = pose->loopTime;
        s->curKeyValue = pose->curKeyValue;
        s->saved = 0;
        portAnimPoseMainBody(s->poseId, s);
        s->postLfz = pose->lastFrameZero;
        s->postLft = pose->lastFrameTime;
        __atomic_store_n(&s->state, APJ_DONE, __ATOMIC_RELEASE);
    }
}

// Waits for a slot the worker holds; returns its state (DONE, or SETTLED after a cancel).
static u32 portAnimPreClaim(PortAnimSlot* s) {
    u32 st = __atomic_load_n(&s->state, __ATOMIC_ACQUIRE);
    if (st == APJ_PENDING) {
        u32 expect = APJ_PENDING;
        if (__atomic_compare_exchange_n(&s->state, &expect, APJ_CANCELLED, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            s->state = APJ_SETTLED;
            return APJ_CANCELLED;
        }
        st = expect;
    }
    if (st == APJ_RUNNING) {
        u64 t0 = plat_ticks();
        do {
            __asm__ volatile("yield");
            st = __atomic_load_n(&s->state, __ATOMIC_ACQUIRE);
        } while (st == APJ_RUNNING);
        s_apj_stats.waits++;
        s_apj_stats.wait_ticks += plat_ticks() - t0;
    }
    return st;
}

static void portAnimPreSettleSlot(PortAnimSlot* s, int at_end) {
    u32 st = portAnimPreClaim(s);
    if (st == APJ_CANCELLED) {
        s_apj_stats.cancelled++;
    } else if (st == APJ_DONE) {
        for (u32 q = 0; q < 96 && !at_end; q++) {
            if (s_apj_site_n[q][0] == (u32)s_apj_site || s_apj_site_n[q][0] == 0) {
                s_apj_site_n[q][0] = (u32)s_apj_site;
                s_apj_site_n[q][1]++;
                break;
            }
        }
        portAnimPreRestore(s);
        s->state = APJ_SETTLED;
        if (at_end) {
            s_apj_stats.unused++;
        } else {
            s_apj_stats.settled++;
        }
    }
}

// Any driver access to pose poseId (and its paper overlay) other than its animPoseMain call.
static void portAnimPreSettle(s32 poseId) {
    if (poseId < 0 || poseId >= wp->totalPoses) {
        return;
    }
    u32 idx = s_apj_slot_of[poseId];
    if (idx != 0) {
        portAnimPreSettleSlot(&s_apj_slots[idx - 1], 0);
    }
    s32 paper = wp->poses[poseId].paperId;
    if (paper >= 0 && paper < wp->totalPoses && (idx = s_apj_slot_of[paper]) != 0) {
        portAnimPreSettleSlot(&s_apj_slots[idx - 1], 0);
    }
}

static void portAnimPreSettleAll(void) {
    for (u32 i = 0; i < s_apj_n; i++) {
        portAnimPreSettleSlot(&s_apj_slots[i], 0);
    }
}

static void portAnimPreMismatch(const char* what, s32 poseId) {
    s_apj_stats.mismatches++;
    if (s_apj_logged < 20) {
        s_apj_logged++;
        PLOG_W("[ANIMPREJOB] mismatch: %s, pose %ld", what, (long)poseId);
    }
}

// animprejob=2 on a hit: keep the worker's result, restore the backup, run the call as the game does, compare.
static void portAnimPreVerify(PortAnimSlot* s, AnimationPose* pose) {
    const u32 accum = (u32)s->nA * sizeof(Vec) + (u32)s->nB * sizeof(Vec) + apjSize4((u32)s->nC) + (u32)s->nD * 4u +
                      (u32)s->nE * sizeof(AnimTexMtx);
    const u32 out = (u32)s->nA * sizeof(Vec) + (u32)s->nB * sizeof(Vec) + (u32)s->nD * 4u;
    const u32 need = APJ_SCAL_LEN + 12u + accum + out;
    if (need > s_apj_vbuf_cap) {
        u8* p = realloc(s_apj_vbuf, need);
        if (p == NULL) {
            OSInitFastCast();
            return; // keep the worker's result, nothing compared
        }
        s_apj_vbuf = p;
        s_apj_vbuf_cap = need;
    }
    // the worker's result: the scalars, the accumulation buffers and the outputs, in that order
    u8* v = s_apj_vbuf;
    PortAnimSlot cur = *s;
    cur.bk = v + APJ_SCAL_LEN + 12u;
    cur.bkOut = cur.bk + accum;
    memcpy(v, (const u8*)pose + APJ_SCAL_OFF, APJ_SCAL_LEN);
    memcpy(v + APJ_SCAL_LEN, &pose->scaleZFlip, 4);
    memcpy(v + APJ_SCAL_LEN + 4, &pose->loopTime, 4);
    memcpy(v + APJ_SCAL_LEN + 8, &pose->curKeyValue, 4);
    portAnimPreSaveAccum(&cur, pose);
    portAnimPreSaveOut(&cur, pose, (const u8*)pose->vtxArrayPos, (const u8*)pose->vtxArrayNrm);
    portAnimPreRestore(s);
    portAnimPoseMainBody(s->poseId, NULL);
    // the vertical-retrace callback advances renderTime and renderFieldTime at any moment (as on the GameCube): a clock that moved
    // since the key was taken makes the call run again read other times than the worker did, so that hit is not compared
    if (gp->renderFieldTime != s->key.renderFieldTime || gp->renderTime != s->key.renderTime) {
        s_apj_stats.vskip++;
        return;
    }
    s_apj_stats.compared++;
    if (memcmp(v, (const u8*)pose + APJ_SCAL_OFF, APJ_SCAL_LEN) != 0 || memcmp(v + APJ_SCAL_LEN, &pose->scaleZFlip, 4) != 0 ||
        memcmp(v + APJ_SCAL_LEN + 4, &pose->loopTime, 4) != 0 || memcmp(v + APJ_SCAL_LEN + 8, &pose->curKeyValue, 4) != 0) {
        portAnimPreMismatch("frame, keyframe or loop values", s->poseId);
        for (u32 q = 0; q < APJ_SCAL_LEN; q++) {
            if (v[q] != ((const u8*)pose + APJ_SCAL_OFF)[q]) {
                PLOG_W("[ANIMPREJOB]   pose offset 0x%lx: worker %02x, call %02x; type %ld rate %f", (unsigned long)(APJ_SCAL_OFF + q),
                       (unsigned)v[q], (unsigned)((const u8*)pose + APJ_SCAL_OFF)[q], (long)pose->type, (double)pose->localTimeRate);
                break;
            }
        }
    }
    const u8* d = cur.bk;
    if (memcmp(d, pose->bufferVtxPos, (u32)s->nA * sizeof(Vec)) != 0 ||
        memcmp(d + (u32)s->nA * sizeof(Vec), pose->bufferVtxNrm, (u32)s->nB * sizeof(Vec)) != 0) {
        portAnimPreMismatch("accumulated vertex buffers", s->poseId);
    }
    d += (u32)s->nA * sizeof(Vec) + (u32)s->nB * sizeof(Vec);
    if (memcmp(d, pose->bufferGroupVisibility, (u32)s->nC) != 0) {
        portAnimPreMismatch("group visibility", s->poseId);
    }
    d += apjSize4((u32)s->nC);
    if (memcmp(d, pose->bufferNode, (u32)s->nD * 4u) != 0 ||
        memcmp(d + (u32)s->nD * 4u, pose->bufferTexAnimEntries, (u32)s->nE * sizeof(AnimTexMtx)) != 0) {
        portAnimPreMismatch("accumulated nodes or texture animation", s->poseId);
    }
    d = cur.bkOut;
    if (memcmp(d, pose->vtxArrayPos, (u32)s->nA * sizeof(Vec)) != 0 ||
        memcmp(d + (u32)s->nA * sizeof(Vec), pose->vtxArrayNrm, (u32)s->nB * sizeof(Vec)) != 0) {
        portAnimPreMismatch("vertex arrays", s->poseId);
    }
    d += (u32)s->nA * sizeof(Vec) + (u32)s->nB * sizeof(Vec);
    if (memcmp(d, pose->nodes, (u32)s->nD * 4u) != 0) {
        portAnimPreMismatch("nodes", s->poseId);
    }
}

// The game's animPoseMain call. Returns 1 when the worker's result stands (the call is done).
static int portAnimPreTake(s32 poseId) {
    u32 idx = s_apj_slot_of[poseId];
    if (idx == 0) {
        return 0;
    }
    PortAnimSlot* s = &s_apj_slots[idx - 1];
    u32 st = portAnimPreClaim(s);
    if (st == APJ_CANCELLED) {
        s_apj_stats.late++; // the worker had not started it
        return 0;
    }
    if (st != APJ_DONE) {
        return 0; // settled: evaluated or restored before
    }
    AnimationPose* pose = &wp->poses[poseId];
    PortAnimKey k;
    portAnimPreKey(&k, pose);
    f32 lft = pose->lastFrameTime;
    if ((s32)wp->useFloatScratch == 0 && memcmp(&k, &s->key, sizeof(k)) == 0 && pose->lastFrameZero == s->postLfz &&
        memcmp(&lft, &s->postLft, sizeof(lft)) == 0) {
        s_apj_stats.hits++;
        if (s_apj == 2) {
            portAnimPreVerify(s, pose);
        } else {
            OSInitFastCast(); // as the call does
        }
        s->state = APJ_SETTLED;
        return 1;
    }
    s_apj_stats.keymiss++;
    {
        const PortAnimKey* a = &k;
        const PortAnimKey* b = &s->key;
        int w = 15;
        if ((s32)wp->useFloatScratch != 0) {
            w = 15;
        } else if (a->data != b->data || a->anim != b->anim) {
            w = 0;
        } else if (a->renderFieldTime != b->renderFieldTime || a->renderTime != b->renderTime) {
            w = 1;
        } else if (a->localTime != b->localTime) {
            w = 2;
        } else if (a->flags != b->flags || a->typeFlags != b->typeFlags) {
            w = 3;
        } else if (a->type != b->type || a->fileId != b->fileId || a->animId != b->animId || a->paperId != b->paperId) {
            w = 4;
        } else if (a->localTimeRate != b->localTimeRate) {
            w = 5;
        } else if (a->rotationY != b->rotationY) {
            w = 6;
        } else if (memcmp(a->cam, b->cam, sizeof(a->cam)) != 0) {
            w = 7;
        } else if (memcmp(a->bufs, b->bufs, sizeof(a->bufs)) != 0) {
            w = 8;
        } else {
            w = 14;
        }
        s_apj_why[w]++;
    }
    portAnimPreRestore(s);
    s->state = APJ_SETTLED;
    return 0;
}

// The poses the last window evaluated, evaluated early on the worker. where: 0 camDraw, 1 marioStMain.
static int s_in_camdraw; // ablate=poseeval: between portAnimPreBegin(0) and portAnimPreEnd (camDraw)

void portAnimPreBegin(int where) {
    if (where == 0) {
        s_in_camdraw = 1;
    }
    if (s_apj < 0) {
        s_apj = plat_switch_int("animprejob", 0);
        s_apj_win = plat_switch_int("animprewin", 0);
        if (s_apj != 0) {
            PLOG_I("animprejob=%d: pose evaluation on job worker 0 from %s%s", s_apj, s_apj_win ? "marioStMain" : "camDraw",
                   s_apj == 2 ? ", each hit compared with the call" : "");
        }
    }
    if (s_apj <= 0 || where != s_apj_win || wp->poses == NULL) {
        return;
    }
    if (s_apj_open) {
        portAnimPreEnd(); // the last window had no camDraw
    }
    if (s_apj_slot_of == NULL) {
        s_apj_slot_of = calloc((u32)wp->totalPoses, 1);
        s_apj_stamp = calloc((u32)wp->totalPoses, sizeof(u32));
        if (s_apj_slot_of == NULL || s_apj_stamp == NULL) {
            s_apj = 0;
            return;
        }
    }
    s_apj_stats.windows++;
    s_apj_open = 1;
    u32 nrec = s_apj_rec_n;
    s_apj_rec_n = 0;
    s_apj_gen++;
    if (!plat_job_enabled() || port_gqr[OS_FASTCAST_S8] != ((OS_GQR_S8 << 16) | OS_GQR_S8)) {
        return; // record only (the S8 conversion the worker reads is set by the first OSInitFastCast)
    }
    // sizes and eligibility
    u32 need = 0;
    u32 n = 0;
    for (u32 i = 0; i < nrec; i++) {
        s32 id = s_apj_rec[i];
        AnimationPose* pose = &wp->poses[id];
        if (!(pose->flags & ANIM_POSE_FLAG_USED) || pose->paperId != -1 || (pose->typeFlags & ANIM_POSE_TYPE_SHARED_PAPER) ||
            pose->fileId < 0 || pose->fileId >= wp->totalFiles || !wp->files[pose->fileId].active ||
            wp->files[pose->fileId].handle == NULL || wp->files[pose->fileId].handle->data == NULL) {
            s_apj_stats.skipped++;
            continue;
        }
        const AnimationPoseData* file = animPoseGetBaseData(pose);
        if (file == NULL || pose->animId < 0 || pose->animId >= file->animCount || file->anims[pose->animId].data == NULL) {
            s_apj_stats.skipped++;
            continue;
        }
        PortAnimSlot* s = &s_apj_slots[n++];
        s->poseId = id;
        s->nA = (s32)file->bufferPosNum;
        s->nB = (s32)file->bufferNrmNum;
        s->nC = (s32)file->bufferVisibilityNum;
        s->nD = (s32)file->bufferNodeNum;
        s->nE = (s32)file->bufferTexAnimNum;
        need += 2u * ((u32)s->nA * sizeof(Vec) + (u32)s->nB * sizeof(Vec) + (u32)s->nD * 4u) + apjSize4((u32)s->nC) +
                (u32)s->nE * sizeof(AnimTexMtx);
    }
    if (n == 0) {
        return;
    }
    if (need > s_apj_arena_cap) {
        u8* p = realloc(s_apj_arena, need);
        if (p == NULL) {
            return;
        }
        s_apj_arena = p;
        s_apj_arena_cap = need;
    }
    u8* a = s_apj_arena;
    for (u32 i = 0; i < n; i++) {
        PortAnimSlot* s = &s_apj_slots[i];
        AnimationPose* pose = &wp->poses[s->poseId];
        s->bk = a;
        a += (u32)s->nA * sizeof(Vec) + (u32)s->nB * sizeof(Vec) + apjSize4((u32)s->nC) + (u32)s->nD * 4u +
             (u32)s->nE * sizeof(AnimTexMtx);
        s->bkOut = a;
        a += (u32)s->nA * sizeof(Vec) + (u32)s->nB * sizeof(Vec) + (u32)s->nD * 4u;
        s->saved = 0;
        portAnimPreKey(&s->key, pose);
        s->state = APJ_PENDING;
        s_apj_slot_of[s->poseId] = (u8)(i + 1);
    }
    s_apj_n = n;
    s_apj_stats.submitted += n;
    port_apj_live = 1;
    s_apj_job = plat_job_submit(portAnimPreJob, NULL);
}

// End of camDraw: the poses the game did not evaluate are restored.
void portAnimPreEnd(void) {
    s_in_camdraw = 0;
    if (!s_apj_open) {
        return;
    }
    for (u32 i = 0; i < s_apj_n; i++) {
        portAnimPreSettleSlot(&s_apj_slots[i], 1);
    }
    if (s_apj_job != 0) {
        plat_job_join(s_apj_job); // every slot is settled: a job not started yet takes none
        s_apj_job = 0;
    }
    for (u32 i = 0; i < s_apj_n; i++) {
        s_apj_slot_of[s_apj_slots[i].poseId] = 0;
        s_apj_slots[i].state = APJ_FREE;
    }
    s_apj_n = 0;
    port_apj_live = 0;
    s_apj_open = 0;
}

static inline void portAnimPreRecord(s32 poseId) {
    const AnimationPose* pose = &wp->poses[poseId];
    if ((s32)wp->useFloatScratch == 0 && pose->paperId == -1 && !(pose->typeFlags & ANIM_POSE_TYPE_SHARED_PAPER) &&
        s_apj_stamp[poseId] != s_apj_gen && s_apj_rec_n < APJ_MAX) {
        s_apj_stamp[poseId] = s_apj_gen;
        s_apj_rec[s_apj_rec_n++] = (s16)poseId;
    }
}

void portAnimPreFrame(u32 frame) {
    static u32 s_last;
    portAnimDcReport(frame);
    if (s_apj <= 0 || frame % 120 != 0 || s_apj_stats.windows == s_last) {
        return;
    }
    for (u32 q = 0; q < 96 && s_apj_site_n[q][0] != 0; q++) {
        PLOG_I("[ANIMPREJOB] settle site animdrv.c:%lu %lu", (unsigned long)s_apj_site_n[q][0], (unsigned long)s_apj_site_n[q][1]);
    }
    s_last = s_apj_stats.windows;
    const u64 tpu = PLAT_TICKS_PER_SEC / 1000000u;
    PLOG_I("[ANIMPREJOB] why: data/anim %lu, render time %lu, localTime %lu, flags %lu, ids %lu, rate %lu, rotY %lu, cam %lu, "
           "bufs %lu, post lastFrame %lu, floatscratch %lu; calls in window %lu",
           (unsigned long)s_apj_why[0], (unsigned long)s_apj_why[1], (unsigned long)s_apj_why[2], (unsigned long)s_apj_why[3],
           (unsigned long)s_apj_why[4], (unsigned long)s_apj_why[5], (unsigned long)s_apj_why[6], (unsigned long)s_apj_why[7],
           (unsigned long)s_apj_why[8], (unsigned long)s_apj_why[14], (unsigned long)s_apj_why[15],
           (unsigned long)s_apj_stats.calls);
    PLOG_I("[ANIMPREJOB] frame %lu: %lu windows, %lu poses submitted, %lu skipped; %lu hits, %lu key misses, %lu settled by an "
           "access, %lu not evaluated by the game, %lu taken by the game before the worker; %lu waits %lu us; compared %lu, "
           "mismatches %lu, clock moved (not compared) %lu",
           (unsigned long)frame, (unsigned long)s_apj_stats.windows, (unsigned long)s_apj_stats.submitted,
           (unsigned long)s_apj_stats.skipped, (unsigned long)s_apj_stats.hits, (unsigned long)s_apj_stats.keymiss,
           (unsigned long)s_apj_stats.settled, (unsigned long)s_apj_stats.unused, (unsigned long)s_apj_stats.cancelled,
           (unsigned long)s_apj_stats.waits, (unsigned long)(s_apj_stats.wait_ticks / tpu), (unsigned long)s_apj_stats.compared,
           (unsigned long)s_apj_stats.mismatches, (unsigned long)s_apj_stats.vskip);
}

void animPoseMain(s32 poseId) {
    if (port_gamecnt_on()) {
        port_cnt_animpose();
    }
    if (port_abl_pose && s_in_camdraw) {
        return; // ablate=poseeval (Debug mode, measurement): no pose evaluation inside camDraw
    }
    PC_N(PCN_POSEMAIN, 1);
    PC_N(PCN_POSEMAINCAM, s_in_camdraw);
    if (s_apj_open) {
        s_apj_stats.calls++;
        portAnimPreRecord(poseId);
        if (port_apj_live && portAnimPreTake(poseId)) {
            return;
        }
    }
    {
        const u64 pc_t0 = PC_T();
        portAnimPoseMainBody(poseId, NULL);
        if (s_in_camdraw) {
            PC_ADD(PC_POSEMAIN, pc_t0);
        }
    }
}
#endif
#ifdef TARGET_PORT
#define APM_CPY(d, s, n)                                      \
    do {                                                      \
        adcCopy((u8*)(d), (const u8*)(s), (n), dist);         \
    } while (0)
#else
#define APM_CPY(d, s, n)             memcpy_as4((d), (s), (n))
#define ADC_PF(d, e, v, sz)          ((void)0)
#define ADC_PFK(q, i, cnt, stride)   ((void)0)
#endif
/**
 * Advances pose poseId to the current time and evaluates its animation:
 * works out the frame (at the pose's time rate, looping by the animation's loop range and counting loops),
 * then decodes the keyframes into the pose's node transforms, vertex positions and normals,
 * texture animation and group visibility, blending towards the next keyframe.
 * A pose's own paper overlay is evaluated first.
 */
#ifdef TARGET_PORT
static void portAnimPoseMainBody(s32 poseId, PortAnimSlot* port_slot) {
#else
void animPoseMain(s32 poseId) {
#endif
    s32 frame;
    s32 nA;
    s32 nB;
    s32 nD;
    s32 nextFrame;
    AnimKeyframe* kf;
    AnimKeyframe* kfEnd;
    s32 i;
    AnimationPoseData* file;
    AnimData* anim;
    AnimationPose* poses;
    u8* grpB;
    u8* grpA;
    u8* q;
    f32 key;
    u8* v;
    f32 x;
    f32 y;
    AnimationPose* pose;
    f32 z;
    s32 loop;
    s32 cnt;
    s32 b;
    s32 nC;
    s32 nE;
    f32 t;
    f32 f;
    f32 cur;
    f32 start;
    f32 len;
    f32 tm;
    f32 dt;
    f32 s;
    f32 t2;
    f32 t3;
    u8* p;
    s64 ms;
    s32 paperId;
#ifdef TARGET_PORT
    u32 dist = ADC_DIST;
    int gp_a;
    int gp_o;
    AincState* ast = NULL; /* incremental output state of this pose (game thread, own arrays only) */
    int inc = 0;
#endif

    poses = wp->poses;
    pose = &poses[poseId];
    file = animPoseGetBaseData(pose);
    anim = file->anims[pose->animId].data;
#ifdef TARGET_PORT
    // in a job: no OSInitFastCast (GQR5 belongs to the game thread) and never the shared float scratch
    if (port_slot == NULL) {
        OSInitFastCast();
    }
    if (port_slot == NULL && (s32)wp->useFloatScratch != 0) {
#else
    OSInitFastCast();
    if ((s32)wp->useFloatScratch != 0) {
#endif
        grpA = (u8*)wp->vtxArrayPos;
        grpB = (u8*)wp->vtxArrayNrm;
    } else {
        grpA = (u8*)pose->vtxArrayPos;
        grpB = (u8*)pose->vtxArrayNrm;
    }
    paperId = pose->paperId;
#ifdef TARGET_PORT
    // a job only runs poses without a paper overlay (a change of paperId settles the pose first)
    if (port_slot == NULL && paperId != -1 && !(animPoseGetAnimPosePtr(paperId)->typeFlags & ANIM_POSE_TYPE_SHARED_PAPER)) {
#else
    if (paperId != -1 && !(animPoseGetAnimPosePtr(paperId)->typeFlags & ANIM_POSE_TYPE_SHARED_PAPER)) {
#endif
        animPoseMain(paperId);
    }
    if (anim == NULL)
        return;
#ifdef TARGET_PORT
    if (s_animdc_stat < 0) {
        s_animdc_stat = plat_debug() ? plat_switch_int("animdcstat", 0) : 0;
    }
    if (port_slot != NULL) {
        aincInvalJob(poseId); // the job writes the arrays and restores a backup: the state no longer holds
    } else {
        ast = aincGet(poseId);
        if (ast != NULL && (s32)wp->useFloatScratch != 0) {
            aincInval(ast); // grpA is the shared scratch
            ast = NULL;
        }
    }
#endif
    loop = *(s32*)anim->loopInfo;
    if (pose->type == 0) {
        ms = OSTicksToMilliseconds(gp->renderFieldTime);
    } else {
        ms = OSTicksToMilliseconds(gp->renderTime);
    }
    tm = (f32)(u64)(ms - pose->localTime);
    pose->rawFrame = 60.0f * tm / 1000.0f;
    pose->rawFrame *= pose->localTimeRate;
    cur = pose->rawFrame;
    f = anim->loopInfo[2];
    start = anim->loopInfo[1];
    len = f - start;
    if (0.0f == len) {
        pose->loopTime = cur - start;
    } else if (loop != 0) {
        tm = cur - start;
        if (tm < 0.0f) {
            pose->loopTime = 0.0f;
        } else {
            pose->loopTime = tm / len;
            start = cur - (f32)(s32)pose->loopTime * len;
        }
    } else if (cur < start) {
        pose->loopTime = 0.0f;
    } else if (cur > f) {
        pose->loopTime = (cur - start) / len;
        start = f;
    } else {
        pose->loopTime = (cur - start) / len;
        start = cur;
    }
    pose->localFrame = start;
    key = pose->localFrame;
    cnt = anim->keyframeCount;
    q = (u8*)anim->keyframes;
    for (i = 0; i < cnt; q += 0x2c, i++) {
        ADC_PFK(q, i, cnt, 0x2c);
        if (*(f32*)q > key)
            break;
    }
#ifdef TARGET_PORT
    if (s_animdc_stat > 0 && port_slot == NULL) {
        s_adc_c.scanK += (u32)i;
    }
#endif
    pose->keyframeIdx = i - 1;
    pose->nextKeyframeIdx = pose->keyframeIdx + 1;
    key = pose->localFrame;
    q = (u8*)anim->valueKeys;
    cnt = anim->valueKeyCount;
    for (i = 0; i < cnt; q += 8, i++) {
        ADC_PFK(q, i, cnt, 8 * 4);
        if (*(f32*)q > key)
            break;
    }
#ifdef TARGET_PORT
    if (s_animdc_stat > 0 && port_slot == NULL) {
        s_adc_c.scanV += (u32)i;
    }
#endif
    pose->valueKeyIdx = i - 1;
    pose->nextValueKeyIdx = pose->valueKeyIdx + 1;
    if (loop == 0) {
        if (pose->nextKeyframeIdx >= anim->keyframeCount)
            pose->nextKeyframeIdx = pose->keyframeIdx;
        if (pose->nextValueKeyIdx >= anim->valueKeyCount)
            pose->nextValueKeyIdx = pose->valueKeyIdx;
    }
    pose->curKeyValue = anim->valueKeys[pose->valueKeyIdx].value;
    start = anim->keyframes[pose->keyframeIdx].time;
    tm = pose->localFrame - start;
    if (loop != 0) {
        if (pose->nextKeyframeIdx >= anim->keyframeCount) {
            pose->nextKeyframeIdx = 0;
            len = anim->loopInfo[2] - anim->keyframes[pose->keyframeIdx].time;
        } else {
            len = anim->keyframes[pose->nextKeyframeIdx].time - start;
        }
    } else {
        len = anim->keyframes[pose->nextKeyframeIdx].time - start;
    }
    if (0.0f == len) {
        pose->keyframeBlend = 0.0f;
    } else {
        pose->keyframeBlend = tm / len;
    }
    frame = pose->keyframeIdx;
    nextFrame = pose->nextKeyframeIdx;
    t = pose->keyframeBlend;
    nA = file->bufferPosNum;
    nB = file->bufferNrmNum;
    nC = file->bufferVisibilityNum;
    nD = file->bufferNodeNum;
    nE = file->bufferTexAnimNum;
    if (pose->lastFrameZero != frame) {
#ifdef TARGET_PORT
        if (port_slot != NULL) {
            portAnimPreSaveAccum(port_slot, pose);
        }
        gp_a = ADC_GP_BEGIN(GT2_ANIM_ADV);
        if (ast != NULL) {
            aincInval(ast); // the base arrays change
        }
        if (s_animdc_stat > 0 && port_slot == NULL) {
            s_adc_c.adv++;
            if (pose->lastFrameZero == -1 || pose->lastFrameZero > frame) {
                s_adc_c.reset++;
            }
            if (pose->lastFrameZero >= 0 && pose->lastFrameZero < frame) {
                s_adc_c.advkf += (u32)(frame - pose->lastFrameZero);
            }
        }
#endif
        if (pose->lastFrameZero == -1 || pose->lastFrameZero > frame) {
            kfEnd = &anim->keyframes[frame] + 1;
            kf = anim->keyframes;
            if (nA != 0)
                APM_CPY((u8*)pose->bufferVtxPos, (u8*)file->bufferVtxPos, nA * sizeof(Vec));
            if (nB != 0)
                APM_CPY((u8*)pose->bufferVtxNrm, (u8*)file->nrmVtxBuffer, nB * sizeof(Vec));
            if (nC != 0)
                memcpy(pose->bufferGroupVisibility, file->groupVisibility, nC);
            if (nD != 0)
                APM_CPY((u8*)pose->bufferNode, (u8*)file->nodeData, nD * 4);
            if (nE != 0)
                APM_CPY((u8*)pose->bufferTexAnimEntries, (u8*)file->texAnimEntries, nE * sizeof(AnimTexMtx));
            if (pose->lastFrameZero == -1)
                pose->lastFrameZero = 0;
            s = 0.0625f;
            for (; kf < kfEnd; kf++) {
                {
                    u8* d;
                    u8* e;
                    v = (u8*)pose->bufferVtxPos;
                    d = anim->vtxPosDeltas + kf->vtxPosStart * 4;
                    e = d + kf->vtxPosCount * 4;
                    for (; d < e; d += 4) {
                        v += d[0] * sizeof(Vec);
                        ADC_PF(d, e, v, sizeof(Vec));
                        x = __OSs8tof32((s8*)(d + 1));
                        y = __OSs8tof32((s8*)(d + 2));
                        z = __OSs8tof32((s8*)(d + 3));
                        ((Vec*)v)->x += s * x;
                        ((Vec*)v)->y += s * y;
                        ((Vec*)v)->z += s * z;
                    }
                }
                {
                    u8* d;
                    u8* e;
                    v = (u8*)pose->bufferVtxNrm;
                    d = anim->vtxNrmDeltas + kf->vtxNrmStart * 4;
                    e = d + kf->vtxNrmCount * 4;
                    for (; d < e; d += 4) {
                        v += d[0] * sizeof(Vec);
                        ADC_PF(d, e, v, sizeof(Vec));
                        x = __OSs8tof32((s8*)(d + 1));
                        y = __OSs8tof32((s8*)(d + 2));
                        z = __OSs8tof32((s8*)(d + 3));
                        ((Vec*)v)->x += s * x;
                        ((Vec*)v)->y += s * y;
                        ((Vec*)v)->z += s * z;
                    }
                }
                {
                    u8* d;
                    u8* e;
                    s8* vis;
                    vis = pose->bufferGroupVisibility;
                    d = anim->visDeltas + kf->visStart * 2;
                    e = d + kf->visCount * 2;
                    for (; d < e; d += 2) {
                        vis += d[0];
                        vis[0] += d[1];
                    }
                }
                {
                    u8* d;
                    u8* e;
                    v = (u8*)pose->bufferNode;
                    d = anim->nodeDeltas + kf->nodeStart * 4;
                    e = d + kf->nodeCount * 4;
                    for (; d < e; d += 4) {
                        v += d[0] * 4;
                        ADC_PF(d, e, v, 4);
                        x = __OSs8tof32((s8*)(d + 1));
                        *(f32*)v += s * x;
                    }
                }
                {
                    u8* d;
                    u8* e;
                    v = (u8*)pose->bufferTexAnimEntries;
                    d = (u8*)&anim->texDeltas[kf->texStart];
                    e = d + kf->texCount * sizeof(AnimTexDelta);
                    for (; d < e; d += sizeof(AnimTexDelta)) {
                        v += d[0] * sizeof(AnimTexMtx);
                        v[0] += d[1];
                        ((AnimTexMtx*)v)->transS += ((AnimTexDelta*)d)->transS;
                        ((AnimTexMtx*)v)->transT += ((AnimTexDelta*)d)->transT;
                    }
                }
            }
        } else if (pose->lastFrameZero < frame) {
            kf = &anim->keyframes[pose->lastFrameZero + 1];
            kfEnd = &anim->keyframes[frame + 1];
            s = 0.0625f;
            for (; kf < kfEnd; kf++) {
                {
                    u8* d;
                    u8* e;
                    v = (u8*)pose->bufferVtxPos;
                    d = anim->vtxPosDeltas + kf->vtxPosStart * 4;
                    e = d + kf->vtxPosCount * 4;
                    for (; d < e; d += 4) {
                        v += d[0] * sizeof(Vec);
                        ADC_PF(d, e, v, sizeof(Vec));
                        x = __OSs8tof32((s8*)(d + 1));
                        y = __OSs8tof32((s8*)(d + 2));
                        z = __OSs8tof32((s8*)(d + 3));
                        ((Vec*)v)->x += s * x;
                        ((Vec*)v)->y += s * y;
                        ((Vec*)v)->z += s * z;
                    }
                }
                {
                    u8* d;
                    u8* e;
                    v = (u8*)pose->bufferVtxNrm;
                    d = anim->vtxNrmDeltas + kf->vtxNrmStart * 4;
                    e = d + kf->vtxNrmCount * 4;
                    for (; d < e; d += 4) {
                        v += d[0] * sizeof(Vec);
                        ADC_PF(d, e, v, sizeof(Vec));
                        x = __OSs8tof32((s8*)(d + 1));
                        y = __OSs8tof32((s8*)(d + 2));
                        z = __OSs8tof32((s8*)(d + 3));
                        ((Vec*)v)->x += s * x;
                        ((Vec*)v)->y += s * y;
                        ((Vec*)v)->z += s * z;
                    }
                }
                {
                    u8* d;
                    u8* e;
                    s8* vis;
                    vis = pose->bufferGroupVisibility;
                    d = anim->visDeltas + kf->visStart * 2;
                    e = d + kf->visCount * 2;
                    for (; d < e; d += 2) {
                        vis += d[0];
                        vis[0] += d[1];
                    }
                }
                {
                    u8* d;
                    u8* e;
                    v = (u8*)pose->bufferNode;
                    d = anim->nodeDeltas + kf->nodeStart * 4;
                    e = d + kf->nodeCount * 4;
                    for (; d < e; d += 4) {
                        v += d[0] * 4;
                        ADC_PF(d, e, v, 4);
                        x = __OSs8tof32((s8*)(d + 1));
                        *(f32*)v += s * x;
                    }
                }
                {
                    u8* d;
                    u8* e;
                    v = (u8*)pose->bufferTexAnimEntries;
                    d = (u8*)&anim->texDeltas[kf->texStart];
                    e = d + kf->texCount * sizeof(AnimTexDelta);
                    for (; d < e; d += sizeof(AnimTexDelta)) {
                        v += d[0] * sizeof(AnimTexMtx);
                        v[0] += d[1];
                        ((AnimTexMtx*)v)->transS += ((AnimTexDelta*)d)->transS;
                        ((AnimTexMtx*)v)->transT += ((AnimTexDelta*)d)->transT;
                    }
                }
            }
        }
#ifdef TARGET_PORT
        ADC_GP_END(gp_a);
#endif
    } else {
        if (pose->lastFrameTime > t)
            pose->lastFrameTime = 0.0f;
    }
#ifdef TARGET_PORT
    if (port_slot != NULL && frame <= nextFrame) {
        portAnimPreSaveOut(port_slot, pose, grpA, grpB);
    }
#endif
#ifdef TARGET_PORT
    gp_o = ADC_GP_BEGIN(GT2_ANIM_OUT);
    if (s_animdc_stat > 0 && port_slot == NULL) {
        s_adc_c.calls++;
        s_adc_c.sA += nA;
        s_adc_c.sB += nB;
        s_adc_c.sD += nD;
        if (frame == nextFrame) {
            s_adc_c.same++;
        } else if (frame < nextFrame) {
            s_adc_c.blend++;
            s_adc_c.bA += (u32)anim->keyframes[nextFrame].vtxPosCount;
            s_adc_c.bB += (u32)anim->keyframes[nextFrame].vtxNrmCount;
            s_adc_c.bD += (u32)anim->keyframes[nextFrame].nodeCount;
        }
    }
    if (ast != NULL && frame <= nextFrame) {
        inc = aincUsable(ast, anim, grpA, grpB, (u8*)pose->nodes, (u8*)pose->bufferVtxPos, (u8*)pose->bufferVtxNrm,
                         (u8*)pose->bufferNode, nA, nB, nD);
    }
    if (inc) {
        aincRun(ast, anim, frame, nextFrame, t, grpA, grpB, (u8*)pose->nodes, (u8*)pose->bufferVtxPos,
                (u8*)pose->bufferVtxNrm, (u8*)pose->bufferNode, nA, nB, nD);
    } else
#endif
    if (frame == nextFrame) {
        if (nA != 0)
            APM_CPY(grpA, (u8*)pose->bufferVtxPos, nA * sizeof(Vec));
        if (nB != 0)
            APM_CPY(grpB, (u8*)pose->bufferVtxNrm, nB * sizeof(Vec));
        if (nD != 0)
            APM_CPY((u8*)pose->nodes, (u8*)pose->bufferNode, nD * 4);
    } else if (frame <= nextFrame) {
        AnimKeyframe* nextKf;
        nextKf = &anim->keyframes[nextFrame];
#ifdef TARGET_PORT
        {
            // fused copy + delta add: the same float operations as the blocks below
            s = 0.0625f * t;
            adcBlendVec(grpA, (u8*)pose->bufferVtxPos, nA, anim->vtxPosDeltas + nextKf->vtxPosStart * 4,
                        anim->vtxPosDeltas + nextKf->vtxPosStart * 4 + nextKf->vtxPosCount * 4, s, dist);
            adcBlendVec(grpB, (u8*)pose->bufferVtxNrm, nB, anim->vtxNrmDeltas + nextKf->vtxNrmStart * 4,
                        anim->vtxNrmDeltas + nextKf->vtxNrmStart * 4 + nextKf->vtxNrmCount * 4, s, dist);
            dt = anim->keyframes[nextFrame].time - anim->keyframes[frame].time;
            adcBlendNode((u8*)pose->nodes, (u8*)pose->bufferNode, nD, anim->nodeDeltas + nextKf->nodeStart * 4,
                         anim->nodeDeltas + nextKf->nodeStart * 4 + nextKf->nodeCount * 4, t, dt, dist);
        }
#else
        {
        {
            u8* d;
            u8* e;
            s = 0.0625f * t;
            v = grpA;
            d = anim->vtxPosDeltas + nextKf->vtxPosStart * 4;
            e = d + nextKf->vtxPosCount * 4;
            p = (u8*)pose->bufferVtxPos;
            if (nA != 0)
                memcpy_as4(grpA, p, nA * sizeof(Vec));
            for (; d < e; d += 4) {
                v += d[0] * sizeof(Vec);
                x = __OSs8tof32((s8*)(d + 1));
                y = __OSs8tof32((s8*)(d + 2));
                z = __OSs8tof32((s8*)(d + 3));
                ((Vec*)v)->x += x * s;
                ((Vec*)v)->y += y * s;
                ((Vec*)v)->z += z * s;
            }
        }
        {
            u8* d;
            u8* e;
            u8* nrm;
            nrm = grpB;
            d = anim->vtxNrmDeltas + nextKf->vtxNrmStart * 4;
            e = d + nextKf->vtxNrmCount * 4;
            p = (u8*)pose->bufferVtxNrm;
            if (nB != 0)
                memcpy_as4(grpB, p, nB * sizeof(Vec));
            for (; d < e; d += 4) {
                nrm += d[0] * sizeof(Vec);
                x = __OSs8tof32((s8*)(d + 1));
                y = __OSs8tof32((s8*)(d + 2));
                z = __OSs8tof32((s8*)(d + 3));
                ((Vec*)nrm)->x += x * s;
                ((Vec*)nrm)->y += y * s;
                ((Vec*)nrm)->z += z * s;
            }
        }
        {
            u8* d;
            u8* e;
            u8* node;
            d = anim->nodeDeltas + nextKf->nodeStart * 4;
            e = d + nextKf->nodeCount * 4;
            dt = anim->keyframes[nextFrame].time - anim->keyframes[frame].time;
            p = (u8*)pose->bufferNode;
            node = (u8*)pose->nodes;
            if (nD != 0)
                memcpy_as4(node, p, nD * 4);
            for (; d < e; d += 4) {
                b = (s8)d[3];
                node += d[0] * 4;
                if (b < 0x59 && b > -0x59) {
                    f32 h;
                    x = __OSs8tof32((s8*)(d + 1));
                    t2 = t * t;
                    t3 = apmMul(t, t2);
                    h = -2.0f * t3 + 3.0f * t2;
                    *(f32*)node = *(f32*)node + ((t + (t3 - 2.0f * t2)) * (dt * tanfTbl[(s8)d[2] + 0x59]) +
                                                 h * (0.0625f * x) +
                                                 (t3 - t2) * (dt * tanfTbl[b + 0x59]));
                }
            }
        }
        }
#endif
    }
#ifdef TARGET_PORT
    if (ast != NULL && frame <= nextFrame) {
        if (!inc) {
            aincSetFull(ast, anim, grpA, grpB, (u8*)pose->nodes, (u8*)pose->bufferVtxPos, (u8*)pose->bufferVtxNrm,
                        (u8*)pose->bufferNode, nA, nB, nD, frame, nextFrame);
        }
    }
    ADC_GP_END(gp_o);
#endif
    pose->lastFrameZero = frame;
    pose->lastFrameTime = t;
    if (pose->flags & ANIM_POSE_FLAG_PERA) {
        CameraEntry* cam = camGetPtr(CAMERA_3D);
        f = 57.29579f * (f32)atan2(-(cam->cameraAt.x - cam->cameraPos.x), -(cam->cameraAt.z - cam->cameraPos.z));
        while (f < -360.0f)
            f += 360.0f;
        while (f >= 360.0f)
            f -= 360.0f;
        if (f < 0.0f)
            f += 360.0f;
        f -= pose->rotationY;
        while (f < -360.0f)
            f += 360.0f;
        while (f >= 360.0f)
            f -= 360.0f;
        if ((f > 90.0f && f <= 270.0f) || (f < -90.0f && f >= -270.0f)) {
            pose->scaleZFlip = -1.0f;
        } else {
            pose->scaleZFlip = 1.0f;
        }
    }
}

#endif

#if VERSION <= VERSION_DEMO_JP
/** the demo always builds every matrix and concatenates them all */
static void pushGXModelMtx_TransformNode__(AnimPoseNode* node) {
    Mtx trans, scale, rot, tmp;
    Mtx sc1, sc2, sc3;
    Mtx rc1, rc2, rc3;

    PSMTXTrans(trans, node->translation.x, node->translation.y, node->translation.z);
    PSMTXScale(scale, node->scale.x, node->scale.y, node->scale.z);
    if (0.0f != node->scaleCenter.x || 0.0f != node->scaleCenter.y || 0.0f != node->scaleCenter.z) {
        PSMTXTrans(sc2, -node->scaleCenter.x, -node->scaleCenter.y, -node->scaleCenter.z);
        PSMTXTrans(sc1, node->scaleCenter.x, node->scaleCenter.y, node->scaleCenter.z);
        PSMTXTrans(sc3, node->scaleTranslation.x, node->scaleTranslation.y, node->scaleTranslation.z);
        PSMTXConcat(sc3, sc1, tmp);
        PSMTXConcat(tmp, scale, tmp);
        PSMTXConcat(tmp, sc2, scale);
    }
    PSMTXIdentity(rot);
    if (2.0f * node->rot1.z) {
        PSMTXRotRad(tmp, 'z', 0.017453292f * (2.0f * node->rot1.z));
        PSMTXConcat(rot, tmp, rot);
    }
    if (2.0f * node->rot1.y) {
        PSMTXRotRad(tmp, 'y', 0.017453292f * (2.0f * node->rot1.y));
        PSMTXConcat(rot, tmp, rot);
    }
    if (2.0f * node->rot1.x) {
        PSMTXRotRad(tmp, 'x', 0.017453292f * (2.0f * node->rot1.x));
        PSMTXConcat(rot, tmp, rot);
    }
    if (0.0f != node->rotationCenter.x || 0.0f != node->rotationCenter.y || 0.0f != node->rotationCenter.z) {
        PSMTXTrans(rc2, -node->rotationCenter.x, -node->rotationCenter.y, -node->rotationCenter.z);
        PSMTXTrans(rc1, node->rotationCenter.x, node->rotationCenter.y, node->rotationCenter.z);
        PSMTXTrans(rc3, node->rotationTranslation.x, node->rotationTranslation.y, node->rotationTranslation.z);
        PSMTXConcat(rc3, rc1, tmp);
        PSMTXConcat(tmp, rot, rot);
        PSMTXConcat(rot, rc2, rot);
    }
    g_modeling_mtx_lv++;
    g_modeling_mtx = &g_modeling_mtx_stack[g_modeling_mtx_lv];
    PSMTXConcat(trans, rot, tmp);
    PSMTXConcat(tmp, scale, trans);
    PSMTXConcat(g_modeling_mtx_stack[g_modeling_mtx_lv - 1], trans, g_modeling_mtx_stack[g_modeling_mtx_lv]);
}

/**
 * Pushes the modelling matrix of a joint node (translation, two rotations and a scale,
 * cancelling the parent's scale): demo version, which always builds and concatenates every matrix.
 */
static void pushGXModelMtx_JointNode__(AnimPoseNode* node, f32 sx, f32 sy, f32 sz) {
    Mtx trans, scale, iscale, rot, tmp;

    PSMTXTrans(trans, node->translation.x, node->translation.y, node->translation.z);
    if (sx && sy && sz) {
        PSMTXScale(iscale, 1.0f / sx, 1.0f / sy, 1.0f / sz);
    } else {
        PSMTXScale(iscale, 1.0f, 1.0f, 1.0f);
    }
    PSMTXScale(scale, node->scale.x, node->scale.y, node->scale.z);
    PSMTXIdentity(rot);
    if (node->rot2.z) {
        PSMTXRotRad(tmp, 'z', 0.017453292f * node->rot2.z);
        PSMTXConcat(rot, tmp, rot);
    }
    if (node->rot2.y) {
        PSMTXRotRad(tmp, 'y', 0.017453292f * node->rot2.y);
        PSMTXConcat(rot, tmp, rot);
    }
    if (node->rot2.x) {
        PSMTXRotRad(tmp, 'x', 0.017453292f * node->rot2.x);
        PSMTXConcat(rot, tmp, rot);
    }
    if (2.0f * node->rot1.z) {
        PSMTXRotRad(tmp, 'z', 0.017453292f * (2.0f * node->rot1.z));
        PSMTXConcat(rot, tmp, rot);
    }
    if (2.0f * node->rot1.y) {
        PSMTXRotRad(tmp, 'y', 0.017453292f * (2.0f * node->rot1.y));
        PSMTXConcat(rot, tmp, rot);
    }
    if (2.0f * node->rot1.x) {
        PSMTXRotRad(tmp, 'x', 0.017453292f * (2.0f * node->rot1.x));
        PSMTXConcat(rot, tmp, rot);
    }
    g_modeling_mtx_lv++;
    g_modeling_mtx = &g_modeling_mtx_stack[g_modeling_mtx_lv];
    PSMTXConcat(trans, iscale, tmp);
    PSMTXConcat(tmp, rot, tmp);
    PSMTXConcat(tmp, scale, trans);
    PSMTXConcat(g_modeling_mtx_stack[g_modeling_mtx_lv - 1], trans, g_modeling_mtx_stack[g_modeling_mtx_lv]);
}
#else
/**
 * Pushes the modelling matrix of a plain transform node onto the modelling stack:
 * translation, rotation and scale about their pivot points, building only the parts that are not identity.
 */
static void pushGXModelMtx_TransformNode__(AnimPoseNode* node) {
    Mtx trans, scale, rot, tmp;
    Mtx sc1, sc2, sc3;
    Mtx rc1, rc2, rc3;
    MtxPtr p;
    u32 flags;
    f32 sx, sy, sz;
    f32 rx, ry, rz;
    f32 rcx, rcy, rcz;
    f32 scx, scy, scz;
    f32 rtx, rty, rtz;
    f32 stx, sty, stz;
    f32 tx, ty, tz;

    flags = 0;
    tx = node->translation.x;
    ty = node->translation.y;
    tz = node->translation.z;
    sx = node->scale.x;
    sy = node->scale.y;
    sz = node->scale.z;
    rx = 2.0f * node->rot1.x;
    ry = 2.0f * node->rot1.y;
    rz = 2.0f * node->rot1.z;
    rcx = node->rotationCenter.x;
    rcy = node->rotationCenter.y;
    rcz = node->rotationCenter.z;
    scx = node->scaleCenter.x;
    scy = node->scaleCenter.y;
    scz = node->scaleCenter.z;
    rtx = node->rotationTranslation.x;
    rty = node->rotationTranslation.y;
    rtz = node->rotationTranslation.z;
    stx = node->scaleTranslation.x;
    sty = node->scaleTranslation.y;
    stz = node->scaleTranslation.z;

    if (tx || ty || tz) {
        PSMTXTrans(trans, tx, ty, tz);
        flags |= 1;
    }
    if (sx != 1.0f || sy != 1.0f || sz != 1.0f) {
        PSMTXScale(scale, sx, sy, sz);
        flags |= 2;
    }
    if (scx != 0.0f || scy != 0.0f || scz != 0.0f) {
        if (flags & 2) {
            PSMTXTrans(sc2, -scx, -scy, -scz);
            PSMTXTrans(sc1, scx, scy, scz);
            PSMTXTrans(sc3, stx, sty, stz);
            PSMTXConcat(sc3, sc1, tmp);
            PSMTXConcat(tmp, scale, tmp);
            PSMTXConcat(tmp, sc2, scale);
        } else if (stx || sty || stz) {
            PSMTXTrans(scale, stx, sty, stz);
            flags |= 2;
        }
    }
    PSMTXIdentity(rot);
    if (rz) {
        PSMTXRotRad(tmp, 'z', 0.017453292f * rz);
        PSMTXConcat(rot, tmp, rot);
        flags |= 4;
    }
    if (ry) {
        PSMTXRotRad(tmp, 'y', 0.017453292f * ry);
        PSMTXConcat(rot, tmp, rot);
        flags |= 4;
    }
    if (rx) {
        PSMTXRotRad(tmp, 'x', 0.017453292f * rx);
        PSMTXConcat(rot, tmp, rot);
        flags |= 4;
    }
    if (rcx != 0.0f || rcy != 0.0f || rcz != 0.0f) {
        if (flags & 4) {
            PSMTXTrans(rc2, -rcx, -rcy, -rcz);
            PSMTXTrans(rc1, rcx, rcy, rcz);
            PSMTXTrans(rc3, rtx, rty, rtz);
            PSMTXConcat(rc3, rc1, tmp);
            PSMTXConcat(tmp, rot, rot);
            PSMTXConcat(rot, rc2, rot);
        } else if (rtx || rty || rtz) {
            PSMTXTrans(rot, rtx, rty, rtz);
            flags |= 4;
        }
    }
    g_modeling_mtx_lv++;
    g_modeling_mtx = &g_modeling_mtx_stack[g_modeling_mtx_lv];
    switch (flags) {
        case 0:
            PSMTXIdentity(tmp);
            p = tmp;
            break;
        case 1:
            p = trans;
            break;
        case 2:
            p = scale;
            break;
        case 3:
            PSMTXConcat(trans, scale, tmp);
            p = tmp;
            break;
        case 4:
            p = rot;
            break;
        case 5:
            PSMTXConcat(trans, rot, tmp);
            p = tmp;
            break;
        case 6:
            PSMTXConcat(rot, scale, tmp);
            p = tmp;
            break;
        case 7:
            PSMTXConcat(trans, rot, tmp);
            PSMTXConcat(tmp, scale, trans);
            p = trans;
            break;
    }
    PSMTXConcat(g_modeling_mtx_stack[g_modeling_mtx_lv - 1], p, g_modeling_mtx_stack[g_modeling_mtx_lv]);
}
/**
 * Pushes the modelling matrix of a joint node onto the modelling stack:
 * translation, rotations and scale, with the parent's scale cancelled (sx, sy, sz).
 */
static void pushGXModelMtx_JointNode__(AnimPoseNode* node, f32 sx, f32 sy, f32 sz) {
    Mtx trans, scale, iscale, rot, tmp;
    MtxPtr p;
    u32 flags;
    f32 tx, ty, tz;
    f32 nsx, nsy, nsz;
    f32 r1x, r1y, r1z;
    f32 r2x, r2y, r2z;

    tx = node->translation.x;
    ty = node->translation.y;
    tz = node->translation.z;
    nsx = node->scale.x;
    nsy = node->scale.y;
    nsz = node->scale.z;
    r1x = 2.0f * node->rot1.x;
    r1y = 2.0f * node->rot1.y;
    r1z = 2.0f * node->rot1.z;
    r2x = node->rot2.x;
    r2y = node->rot2.y;
    r2z = node->rot2.z;
    flags = 0;

    if (tx || ty || tz) {
        PSMTXTrans(trans, tx, ty, tz);
        flags |= 1;
    }
    if (1.0f != sx || 1.0f != sy || 1.0f == sz) {
        if (sx && sy && sz) {
            PSMTXScale(iscale, 1.0f / sx, 1.0f / sy, 1.0f / sz);
        } else {
            PSMTXScale(iscale, 1.0f, 1.0f, 1.0f);
        }
        flags |= 2;
    }
    if (1.0f != nsx || 1.0f != nsy || 1.0f == nsz) {
        PSMTXScale(scale, nsx, nsy, nsz);
        flags |= 4;
    }
    PSMTXIdentity(rot);
    if (r2z) {
        PSMTXRotRad(tmp, 'z', 0.017453292f * r2z);
        PSMTXConcat(rot, tmp, rot);
        flags |= 8;
    }
    if (r2y) {
        PSMTXRotRad(tmp, 'y', 0.017453292f * r2y);
        PSMTXConcat(rot, tmp, rot);
        flags |= 8;
    }
    if (r2x) {
        PSMTXRotRad(tmp, 'x', 0.017453292f * r2x);
        PSMTXConcat(rot, tmp, rot);
        flags |= 8;
    }
    if (r1z) {
        PSMTXRotRad(tmp, 'z', 0.017453292f * r1z);
        PSMTXConcat(rot, tmp, rot);
        flags |= 8;
    }
    if (r1y) {
        PSMTXRotRad(tmp, 'y', 0.017453292f * r1y);
        PSMTXConcat(rot, tmp, rot);
        flags |= 8;
    }
    if (r1x) {
        PSMTXRotRad(tmp, 'x', 0.017453292f * r1x);
        PSMTXConcat(rot, tmp, rot);
        flags |= 8;
    }
    g_modeling_mtx_lv++;
    g_modeling_mtx = &g_modeling_mtx_stack[g_modeling_mtx_lv];
    switch (flags) {
        case 0:
            PSMTXIdentity(tmp);
            p = tmp;
            break;
        case 1:
            p = trans;
            break;
        case 2:
            p = iscale;
            break;
        case 3:
            PSMTXConcat(trans, iscale, tmp);
            p = tmp;
            break;
        case 4:
            p = scale;
            break;
        case 5:
            PSMTXConcat(trans, scale, tmp);
            p = tmp;
            break;
        case 6:
            PSMTXConcat(iscale, scale, tmp);
            p = tmp;
            break;
        case 7:
            PSMTXConcat(trans, iscale, tmp);
            PSMTXConcat(tmp, scale, trans);
            p = trans;
            break;
        case 8:
            p = rot;
            break;
        case 9:
            PSMTXConcat(trans, rot, tmp);
            p = tmp;
            break;
        case 10:
            PSMTXConcat(iscale, rot, tmp);
            p = tmp;
            break;
        case 11:
            PSMTXConcat(trans, iscale, tmp);
            PSMTXConcat(tmp, rot, trans);
            p = trans;
            break;
        case 12:
            PSMTXConcat(rot, scale, tmp);
            p = tmp;
            break;
        case 13:
            PSMTXConcat(trans, rot, tmp);
            PSMTXConcat(tmp, scale, trans);
            p = trans;
            break;
        case 14:
            PSMTXConcat(iscale, rot, tmp);
            PSMTXConcat(tmp, scale, trans);
            p = trans;
            break;
        case 15:
            PSMTXConcat(trans, iscale, tmp);
            PSMTXConcat(tmp, rot, trans);
            PSMTXConcat(trans, scale, tmp);
            p = tmp;
            break;
    }
    PSMTXConcat(g_modeling_mtx_stack[g_modeling_mtx_lv - 1], p, g_modeling_mtx_stack[g_modeling_mtx_lv]);
}
#endif

static void animSetMaterial_Texture(s32 texCount, s32* texIdRemap, AnimPoseTexEntry* pTexEntries, AnimTexMtx* animEntries, s32 texBindsCapacity, AnimTexBind* texBinds, AnimationTextureFile* texFile);
#if VERSION <= VERSION_DEMO_JP
/**
 * the demo sets up each texture object, then builds the full texture matrix
 * unless the animation is the identity.
 * The local declaration order is load-bearing: it decides the register colouring (wrapFlags r30, params
 * r23-r29).
 */
static void animSetMaterial_Texture(s32 texCount, s32* texIdRemap, AnimPoseTexEntry* pTexEntries, AnimTexMtx* animEntries, s32 texBindsCapacity, AnimTexBind* texBinds, AnimationTextureFile* texFile) {
    u32 mipmap;
    u32 texId;
    s32 id;
    s32 wrapT;
    TEXDescriptor* desc;
    s32 bindId;
    s32 wrapS;
    s32 i;
    GXTlutObj tlut;
    TEXHeader* hdr;
    GXTexObj obj;
    s32 wrapFlags;
    AnimPoseTexEntry* entry;
    s32 tex2;
    for (i = 0; i < texCount; i++) {
        id = texIdRemap[(u32)((texCount - i) - 1)];
        entry = &pTexEntries[id];
        bindId = entry->bindId + animEntries[id].texBindIdx;
        if ((bindId < 0) || (bindId >= texBindsCapacity)) {
            bindId = 0;
            printf("Error: dispSetTevMode: \203x\201[\203X\203\202\203f\203\213%s \203A\203j\203\201 %s \223\340\202\305 \203t\203\214\201[\203\200\203G\203N\203X\203e\203\223\203V\203\207\203\223\202\314\220\335\222\350\202\252\215s\202\355\202\352\202\304\202\242\202\334\202\267\202\252\201A\212Y\223\226\202\267\202\351\203e\203N\203X\203`\203\203\202\252\202\240\202\350\202\334\202\271\202\361 \nframeExt\224\324\215\206 %d? \202\252\226\263\202\242\202\346\202\244\202\305\202\267\201B\203\202\203f\203\213\202\334\202\275\202\315\203A\203j\203\201\202\311\217C\220\263\202\252\225K\227v\202\305\202\267\201BtextureIdx=%d\n",
                   animPoseGetBaseData(wp->curPose)->fileName,
                   animPoseGetBaseData(wp->curPose)->anims[wp->curPose->animId].name,
                   animEntries[id].texBindIdx, entry->bindId);
        }
        wrapFlags = entry->wrapFlags;
        texId = texBinds[bindId].texId;
        if (texBinds[bindId].texType != 0) {
            continue;
        }
        tex2 = texId; // FAKE: s32 copy after the continue: texId loads into r4 for the first TEXGet, then mr r20,r4 as in the target
        if (TEXGet(*((TEXPalette**)texFile->handle->data), texId)->CLUTHeader) {
            desc = TEXGet(*((TEXPalette**)texFile->handle->data), tex2);
            hdr = desc->textureHeader;
            wrapS = hdr->wrapS;
            wrapT = hdr->wrapT;
            if (wrapFlags >= 0) {
                if (wrapFlags & 4) {
                    wrapS = GX_MIRROR;
                } else {
                    wrapS = wrapFlags;
                    wrapS = wrapS & 1;
                }
                if (wrapFlags & 8) {
                    wrapT = GX_MIRROR;
                } else {
                    wrapT = (wrapFlags >> 1) & 1;
                }
            }
            mipmap = hdr->minLOD != hdr->maxLOD;
            GXInitTlutObj(&tlut, desc->CLUTHeader->data, desc->CLUTHeader->format, desc->CLUTHeader->numEntries);
            GXInitTexObjCI(&obj, desc->textureHeader->data, desc->textureHeader->width, desc->textureHeader->height, (GXCITexFmt)desc->textureHeader->format, wrapS, wrapT, mipmap, 0);
            hdr = desc->textureHeader;
            GXInitTexObjLOD(&obj, hdr->minFilter, hdr->magFilter, hdr->minLOD, hdr->maxLOD, hdr->LODBias, (GXBool)0, hdr->edgeLODEnable, GX_ANISO_1);
            GXLoadTlut(&tlut, 0);
            GXLoadTexObj(&obj, (GXTexMapID)i);
        } else {
            desc = TEXGet(*((TEXPalette**)texFile->handle->data), tex2);
            hdr = desc->textureHeader;
            wrapS = hdr->wrapS;
            wrapT = hdr->wrapT;
            if (wrapFlags >= 0) {
                if (wrapFlags & 4) {
                    wrapS = GX_MIRROR;
                } else {
                    // FAKE: `!= 0` (same value, wrapFlags & 1 is 0 or 1) leaves a temp beside wrapFlags that lifts it to r30; with the
                    // plain `wrapFlags & 1` the branch becomes a li/bne select, and the two-step form of the CI path keeps wrapFlags at r22
                    wrapS = (wrapFlags & 1) != 0;
                }
                if (wrapFlags & 8) {
                    wrapT = GX_MIRROR;
                } else {
                    wrapT = (wrapFlags >> 1) & 1;
                }
            }
            GXInitTexObj(&obj, hdr->data, hdr->width, hdr->height, (GXTexFmt)hdr->format, wrapS, wrapT, hdr->minLOD != hdr->maxLOD);
            hdr = desc->textureHeader;
            GXInitTexObjLOD(&obj, hdr->minFilter, hdr->magFilter, hdr->minLOD, hdr->maxLOD, hdr->LODBias, (GXBool)0, hdr->edgeLODEnable, GX_ANISO_1);
            GXLoadTexObj(&obj, (GXTexMapID)i);
        }
    }
    {
        // FAKE: the texture-matrix pass is a block here rather than an inlined helper (as an inline its counter colours r21 not
        // r22); j is a one-element array (an IRO temp, so j colours r20 and texMtx r21), and the dead gz guard keeps k = 0 from
        // being propagated into j, giving the target's li r22,0 / mr r20,r22 (the guard leaves no code after RA)
        s32 gz;
        s32 texMtx;
        f32 scaleS;
        f32 scaleT;
        f32 transS;
        f32 transT;
        Mtx m;
        AnimTexMtx* anim;
        f32 rotate;
        Mtx tmp;
        s32 j[1];
        s32 k;
        k = 0;
        // FAKE: dead guard (see the block note above); the demos need it, JP builds the same without it
        gz = 0;
        if (gz != 0) {
            k = 0;
        }
        for (j[0] = k; k < texCount; k++, j[0] += 3) {
            anim = &animEntries[texIdRemap[(u32)((texCount - k) - 1)]];
            scaleS = anim->scaleS;
            scaleT = anim->scaleT;
            transS = anim->transS;
            transT = anim->transT;
            rotate = anim->rotate;
            if (scaleS == 1.0f && scaleT == 1.0f && transS == 0.0f && transT == 0.0f && rotate == 0.0f) {
                GXSetTexCoordGen2((GXTexCoordID)k, GX_TG_MTX2x4, (GXTexGenSrc)(GX_TG_TEX0 + k), GX_IDENTITY, (GXBool)0, GX_PTIDENTITY);
                continue;
            }
            PSMTXIdentity(m);
            PSMTXTrans(tmp, 0.5f, 0.5f, 0.0f);
            PSMTXConcat(m, tmp, m);
            PSMTXRotRad(tmp, 'z', 0.017453292f * (-rotate));
            PSMTXConcat(m, tmp, m);
            PSMTXTrans(tmp, -0.5f, -0.5f, 0.0f);
            PSMTXConcat(m, tmp, m);
            PSMTXTrans(tmp, transS, (1.0f - transT) - scaleT, 0.0f);
            PSMTXConcat(m, tmp, m);
            PSMTXScale(tmp, scaleS, scaleT, 0.0f);
            PSMTXConcat(m, tmp, m);
            texMtx = GX_TEXMTX0 + j[0];
            GXSetTexCoordGen2((GXTexCoordID)k, GX_TG_MTX2x4, (GXTexGenSrc)(GX_TG_TEX0 + k), texMtx, (GXBool)0, GX_PTIDENTITY);
            GXLoadTexMtxImm(m, texMtx, GX_MTX2x4);
        }
    }
}
#else
/**
 * Loads a shape's textures: sets up each texture object from the pose's texture file (wrap modes and filters
 * from its binding) and loads it with its animated texture matrix.
 */
static void animSetMaterial_Texture(s32 texCount_, s32* texIdRemap_, AnimPoseTexEntry* pTexEntries_, AnimTexMtx* animEntries, s32 texBindsCapacity, AnimTexBind* texBinds, AnimationTextureFile* texFile) {
    s32 texCount;
    s32* texIdRemap;
    AnimPoseTexEntry* pTexEntries;
    s32 wrapT;
    s32 gz;
    s32 wrapFlags;
    s32 bindId;
    Mtx rot;
    Mtx trans;
    MtxPtr m;
    TEXHeader* hdr;
    u32 flags;
    AnimTexMtx* anim;
    u32 texId;
    s32 texMtx;
    u32 j;
    TEXDescriptor* desc;
    f32 scaleS;
    f32 scaleT;
    GXTexObj obj;
    GXTlutObj tlut;
    f32 transS;
    s32 i[1];
    Mtx scale;
    Mtx tmp;
    s32 wrapS;
    f32 transT;
    f32 rotate;
    u32 mipmap;
    // FAKE: texCount/texIdRemap/pTexEntries copied into locals (kept as separate webs by the dead guard before loop 2); the incoming
    // param nodes then neighbour the other params and m but not the counter, which with the counter as a one-element array
    // (IRO @ temp, numbered above m) makes the counter colour last (r23) and the 7 params r24..r30 in order, as in the target
    texCount = texCount_;
    texIdRemap = texIdRemap_;
    pTexEntries = pTexEntries_;
    for (i[0] = 0; i[0] < texCount; i[0]++) {
        s32 tex2;
        AnimPoseTexEntry* entry;
        s32 id;
        id = texIdRemap[(u32)((texCount - i[0]) - 1)];
        entry = &pTexEntries[id];
        bindId = entry->bindId + animEntries[id].texBindIdx;
        if ((bindId < 0) || (bindId >= texBindsCapacity)) {
            bindId = 0;
            printf("Error: dispSetTevMode: \203x\201[\203X\203\202\203f\203\213%s \203A\203j\203\201 %s \223\340\202\305 \203t\203\214\201[\203\200\203G\203N\203X\203e\203\223\203V\203\207\203\223\202\314\220\335\222\350\202\252\215s\202\355\202\352\202\304\202\242\202\334\202\267\202\252\201A\212Y\223\226\202\267\202\351\203e\203N\203X\203`\203\203\202\252\202\240\202\350\202\334\202\271\202\361 \nframeExt\224\324\215\206 %d? \202\252\226\263\202\242\202\346\202\244\202\305\202\267\201B\203\202\203f\203\213\202\334\202\275\202\315\203A\203j\203\201\202\311\217C\220\263\202\252\225K\227v\202\305\202\267\201BtextureIdx=%d\n",
                   animPoseGetBaseData(wp->curPose)->fileName,
                   animPoseGetBaseData(wp->curPose)->anims[wp->curPose->animId].name,
                   animEntries[id].texBindIdx, entry->bindId); // correctness: target passes frameExt (r6) and textureIdx (r7) for the two %d
        }
        wrapFlags = entry->wrapFlags;
        texId = texBinds[bindId].texId;
        if (texBinds[bindId].texType != 0) {
            continue;
        }
        tex2 = texId; // FAKE: s32 copy after the continue: texId loads into r4 for the first TEXGet, then mr r19,r4 as in the target
        if (TEXGet(*((TEXPalette**)texFile->handle->data), texId)->CLUTHeader) {
            desc = TEXGet(*((TEXPalette**)texFile->handle->data), tex2);
            hdr = desc->textureHeader;
            wrapS = hdr->wrapS;
            wrapT = hdr->wrapT;
            if (wrapFlags >= 0) {
                if (wrapFlags & 4) {
                    wrapS = GX_MIRROR;
                } else {
                    wrapS = wrapFlags;
                    wrapS = wrapS & 1;
                }
                if (wrapFlags & 8) {
                    wrapT = GX_MIRROR;
                } else {
                    wrapT = (wrapFlags >> 1) & 1;
                }
            }
            mipmap = hdr->minLOD != hdr->maxLOD;
            GXInitTlutObj(&tlut, desc->CLUTHeader->data, desc->CLUTHeader->format, desc->CLUTHeader->numEntries);
            GXInitTexObjCI(&obj, desc->textureHeader->data, desc->textureHeader->width, desc->textureHeader->height, (GXCITexFmt)desc->textureHeader->format, wrapS, wrapT, mipmap, 0);
            hdr = desc->textureHeader;
            GXInitTexObjLOD(&obj, hdr->minFilter, hdr->magFilter, hdr->minLOD, hdr->maxLOD, hdr->LODBias, (GXBool)0, hdr->edgeLODEnable, GX_ANISO_1);
            GXLoadTlut(&tlut, 0);
            GXLoadTexObj(&obj, (GXTexMapID)i[0]);
        } else {
            desc = TEXGet(*((TEXPalette**)texFile->handle->data), tex2);
            hdr = desc->textureHeader;
            wrapS = hdr->wrapS;
            wrapT = hdr->wrapT;
            if (wrapFlags >= 0) {
                if (wrapFlags & 4) {
                    wrapS = GX_MIRROR;
                } else {
                    wrapS = wrapFlags;
                    wrapS = wrapS & 1;
                }
                if (wrapFlags & 8) {
                    wrapT = GX_MIRROR;
                } else {
                    wrapT = (wrapFlags >> 1) & 1;
                }
            }
            GXInitTexObj(&obj, hdr->data, hdr->width, hdr->height, (GXTexFmt)hdr->format, wrapS, wrapT, hdr->minLOD != hdr->maxLOD);
            hdr = desc->textureHeader;
            GXInitTexObjLOD(&obj, hdr->minFilter, hdr->magFilter, hdr->minLOD, hdr->maxLOD, hdr->LODBias, (GXBool)0, hdr->edgeLODEnable, GX_ANISO_1);
            GXLoadTexObj(&obj, (GXTexMapID)i[0]);
        }
    }

    // FAKE: dead int guard (no code after RA) keeps the three copies from being propagated away
    gz = 0;
    if (gz != 0) {
        texCount = 0;
        texIdRemap = 0;
        pTexEntries = 0;
    }
    for (i[0] = 0; i[0] < texCount; i[0]++) {
        flags = 0;
        anim = &animEntries[texIdRemap[(u32)((texCount - i[0]) - 1)]];
        rotate = anim->rotate;
        scaleS = anim->scaleS;
        scaleT = anim->scaleT;
        transS = anim->transS;
        transT = anim->transT;
        if (rotate != 0.0f) {
            flags |= 1;
            PSMTXTrans(tmp, 0.5f, 0.5f, 0.0f);
            PSMTXRotRad(rot, 'z', 0.017453292f * (-rotate));
            PSMTXConcat(tmp, rot, trans);
            PSMTXTrans(tmp, -0.5f, -0.5f, 0.0f);
            PSMTXConcat(trans, tmp, rot);
        }
        if (((transS != 0.0f) || (transT != 0.0f)) || (scaleT != 0.0f)) {
            flags |= 2;
            PSMTXTrans(trans, transS, (1.0f - transT) - scaleT, 0.0f);
        }
        if ((scaleS != 1.0f) || (scaleT != 1.0f)) {
            flags |= 4;
            PSMTXScale(scale, scaleS, scaleT, 1.0f);
        }
        switch (flags) {
            case 0:
                GXSetTexCoordGen2((GXTexCoordID)i[0], GX_TG_MTX2x4, (GXTexGenSrc)(GX_TG_TEX0 + i[0]), GX_IDENTITY, (GXBool)0, GX_PTIDENTITY);
                continue;

            case 1:
                m = rot;
                break;

            case 2:
                m = trans;
                break;

            case 3:
                PSMTXConcat(rot, trans, tmp);
                m = tmp;
                break;

            case 4:
                m = scale;
                break;

            case 5:
                PSMTXConcat(rot, scale, tmp);
                m = tmp;
                break;

            case 6:
                PSMTXConcat(trans, scale, tmp);
                m = tmp;
                break;

            case 7:
                PSMTXConcat(rot, trans, tmp);
                PSMTXConcat(tmp, scale, trans);
                m = trans;
                break;
        }

        j = (u32)i[0] * 3; // FAKE: unsigned multiply (i >= 0, same value) shifts loop-2 colouring toward target
        texMtx = GX_TEXMTX0 + j;
        GXSetTexCoordGen2((GXTexCoordID)i[0], GX_TG_MTX2x4, (GXTexGenSrc)(GX_TG_TEX0 + i[0]), texMtx, (GXBool)0, GX_PTIDENTITY);
        GXLoadTexMtxImm(m, texMtx, GX_MTX2x4);
    }
}
#endif

#ifdef TARGET_PORT
/* npcmemo (port3ds/gxmemo.h): animSetMaterial_Texture reads its arguments, the pose's texture-animation entries, the
 * texture bindings and each texture's descriptor (header words, palette header words) and nothing else, so the key is
 * all of those, word for word; the memo skips the call when the key equals an earlier call's and the texture maps,
 * texgens, texture matrices and TLUT 0 it wrote are still in place. A call with more than 2 textures or a bad binding
 * (the original prints an error) runs the original. */
static void animSetMaterial_TextureMemo(s32 texCount, s32* texIdRemap, AnimPoseTexEntry* pTexEntries, AnimTexMtx* animEntries, s32 texBindsCapacity, AnimTexBind* texBinds, AnimationTextureFile* texFile) {
    u32 key[GXMEMO_KEY_MAX];
    u32 n = 0;
    int m = GXMEMO_OFF;
    if (texCount > 0 && texCount <= 2) {
        TEXPalette* pal = *((TEXPalette**)texFile->handle->data);
        key[n++] = (u32)texCount;
        key[n++] = (u32)(uintptr_t)pal;
        for (s32 i = 0; i < texCount; i++) {
            s32 id = texIdRemap[(u32)((texCount - i) - 1)];
            AnimPoseTexEntry* entry = &pTexEntries[id];
            AnimTexMtx* anim = &animEntries[id];
            s32 bindId = entry->bindId + anim->texBindIdx;
            if (bindId < 0 || bindId >= texBindsCapacity) {
                n = 0;
                break;
            }
            key[n++] = (u32)entry->wrapFlags;
            key[n++] = (u32)texBinds[bindId].texType;
            if (texBinds[bindId].texType == 0) {
                TEXDescriptor* desc = TEXGet(pal, texBinds[bindId].texId);
                key[n++] = (u32)(uintptr_t)desc->CLUTHeader;
                memcpy(&key[n], desc->textureHeader, sizeof(TEXHeader));
                n += sizeof(TEXHeader) / 4;
                if (desc->CLUTHeader != NULL) {
                    memcpy(&key[n], desc->CLUTHeader, sizeof(CLUTHeader));
                    n += sizeof(CLUTHeader) / 4;
                }
            }
            memcpy(&key[n++], &anim->rotate, 4);
            memcpy(&key[n++], &anim->scaleS, 4);
            memcpy(&key[n++], &anim->scaleT, 4);
            memcpy(&key[n++], &anim->transS, 4);
            memcpy(&key[n++], &anim->transT, 4);
        }
        if (n != 0) {
            m = gx_memo_enter(GXMEMO_TEX, key, n);
            if (m == GXMEMO_SKIP) {
                return;
            }
        }
    }
    animSetMaterial_Texture(texCount, texIdRemap, pTexEntries, animEntries, texBindsCapacity, texBinds, texFile);
    if (m == GXMEMO_RUN) {
        gx_memo_leave(GXMEMO_TEX, key, n);
    }
}
// the callers below (renderProc and the shape-draw path) take the memo
#define animSetMaterial_Texture animSetMaterial_TextureMemo
#endif

/**
 * Replaces the shape's texture of kind texType with texObj (and texture matrix mtx, if given),
 * for paper overlays and other substituted textures; TRUE if the shape uses such a texture.
 */
inline BOOL animSetMaterial_ChangeTexture(AnimationPoseData* data, AnimPoseShapeDraw* draw, AnimationPose* pose, GXTexObj* texObj, void** texData, Mtx mtx, s32 texType) {
    AnimTexBind* bind;
    s32 bindCount;
    AnimTexMtx* texAnim;
    AnimPoseTexEntry* texEntry;
    s32 texCount;
    s32 dataId, bindId, frameExt;
    GXTexObj* smartObj;
    int i;

    bind = data->texBinds;
    bindCount = data->texBindCount;
    texAnim = pose->texAnimEntries;
    texEntry = data->texData;
    texCount = draw->texCount;

    for (i = 0; i < texCount; i++) {
        dataId = texCount - i - 1;
        dataId = draw->texDataIds[dataId];
        frameExt = texAnim[dataId].texBindIdx;
        bindId = texEntry[dataId].bindId + texAnim[dataId].texBindIdx;
        if (bindId < 0 || bindId >= bindCount) {
            bindId = 0;
            //"Error: animSetMaterial_ChangeTexture: テクスチャがありません frameExt=%d\n"
            printf("Error: animSetMaterial_ChangeTexture: "
                   "\x83\x65\x83\x4E\x83\x58\x83\x60\x83\x83\x82\xAA\x82\xA0\x82\xE8\x82\xDC\x82\xB9\x82\xF1 "
                   "frameExt=%d\n",
                   frameExt);
        }
        if (bind[bindId].texType == texType) {
            if (texObj) {
                smartObj = smartTexObj(texObj, texData);
                GXLoadTexObj(smartObj, i);
                if (mtx) {
                    GXLoadTexMtxImm(mtx, GX_TEXMTX0 + (u32)(i * 3), GX_MTX2x4);
                    GXSetTexCoordGen(i, GX_TG_MTX2x4, GX_TG_TEX0 + i, GX_TEXMTX0 + (u32)(i * 3));
                } else {
                    GXSetTexCoordGen(i, GX_TG_MTX2x4, GX_TG_TEX0 + i, GX_IDENTITY);
                }
            }
            return TRUE;
        }
    }
    return FALSE;
}

/**
 * Sets GX culling for a shape's cull mode.
 * The demo map has one static local tbl$1109 that materialProc and renderProc both read,
 * so the table sits in a helper both inline.
 */
static inline void animSetCullMode(s32 cullMode) {
    static s32 tbl[4] = {2, 1, 3, 0};
    GXSetCullMode(tbl[cullMode]);
}

/**
 * Sets up the material of shape shapeId for draw stage xluStage:
 * the matrices, lighting, cull mode, alpha test and blending, the tint colours and textures,
 * including substituted paper textures.
 */
static void materialProc(s32 shapeId, s32 xluStage) {
    AnimationPoseData* cd;
    int i;
    s32 drawCount;
    AnimPoseShapeDraw* draw;
    CameraEntry* camera;
    AnimationPose* pose;
    GXTexObj* texObj;
    GXTexObj* currTexObj;
    BOOL texChange1;
    BOOL check1;
    s32 dispMode;
    AnimPoseShape* shape;
#if VERSION >= VERSION_JP
    Mtx camMtx;
    Mtx invCamMtx;
#endif
    Vec lightPos;
    if (shapeId != (-1)) {
#if VERSION >= VERSION_JP
        camera = camGetCurPtr();
        PSMTXConcat(camera->view, *g_modeling_mtx, camMtx);
        GXLoadPosMtxImm(camMtx, 0);
        PSMTXInvXpose(camMtx, invCamMtx);
        GXLoadNrmMtxImm(invCamMtx, 0);
        GXSetCurrentMtx(0);
#endif
        shape = &wp->curPoseData->shapes[shapeId];
        dispMode = shape->dispMode;
        drawCount = shape->shapeDrawCount;
        draw = &wp->curPoseData->draws[shape->shapeDrawStart];
        if ((dispMode == 0 && wp->currDispMode == 2) || dispMode == wp->currDispMode || wp->curPose->materialColor.a != 0xFF || wp->curPose->materialColor2.a != 0xFF) {
            animSetCullMode(shape->cullMode);
            for (i = 0; i < drawCount; i++, draw++) {
                s32 texCount = draw->texCount;
                if ((u32)wp->curPose->disableDraw == 0) {
                    lightPos = (Vec){0.0f, 0.0f, 0.0f};
                    PSMTXMultVec(*g_modeling_mtx, &lightPos, &lightPos);
                    mapSetMaterialLight(wp->curPose->materialLightFlag, lightPos);
                    animSetMaterial_Texture(draw->texCount, draw->texDataIds, wp->curPoseData->texData, wp->curPose->texAnimEntries, wp->curPoseData->texBindCount, wp->curPoseData->texBinds, &wp->textures[wp->files[wp->curPose->fileId].textureId]);
                    mapSetMaterialLastStageBlend(wp->curPose->materialFlag, wp->curPose->materialColor, wp->curPose->materialColor2);
                    camera = camGetPtr(CAMERA_3D);
                    if (camGetCurPtr() == camera) {
                        mapSetMaterialFog();
                    }
                    mapSetMaterialTev(texCount, draw->drawMode, wp->curPose->materialFlag, *g_modeling_mtx);
                }
                pose = wp->curPose;
                if ((u32)pose->typeFlags != 0) {
                    cd = wp->curPoseData;
                    texChange1 = animSetMaterial_ChangeTexture(cd, draw, pose, wp->texObjs[0], wp->texDatas[0], *wp->paperMtxPtr[0], 1);
                    check1 = texChange1;
                    if (!texChange1) {
                        cd = wp->curPoseData;
                        check1 = animSetMaterial_ChangeTexture(cd, draw, wp->curPose, wp->texObjs[1], wp->texDatas[1], *wp->paperMtxPtr[1], 2);
                    }
                    if (check1 && (!draw->drawMode)) {
                        currTexObj = wp->curTexObj;
                        if (currTexObj) {
                            smartTexObj(currTexObj, wp->curTexData);
                            if (wp->currDispMode != 3) {
                                GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
                                GXSetBlendMode(GX_BM_NONE, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
                                GXSetZCompLoc(GX_FALSE);
                                GXSetAlphaCompare(GX_GEQUAL, 0x80, GX_AOP_OR, GX_NEVER, 0);
                            }
                            texObj = wp->texObjs[texChange1 == 0];
                            if (texObj) {
                                GXLoadTexObj(texObj, GX_TEXMAP0);
                                GXSetTexCoordGen2(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_TEXMTX0, GX_FALSE, GX_PTIDENTITY);
                                GXLoadTexMtxImm(*wp->paperMtxPtr[!texChange1], GX_TEXMTX0, GX_MTX2x4);
                            }
                            GXLoadTexObj(currTexObj, GX_TEXMAP1);
                            GXSetTexCoordGen2(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX0, GX_TEXMTX1, GX_FALSE, GX_PTIDENTITY);
                            GXLoadTexMtxImm(*wp->paperMtxPtr[2], GX_TEXMTX1, GX_MTX2x4);
                            mapSetMaterialTev(2, 12, wp->curPose->materialFlag, *g_modeling_mtx);
                        }
                    }
                }
                { // own pose web for the third ChangeTexture copy (a split web of pose numbers below cd)
                    AnimationPose* pose2;
                    pose2 = wp->curPose;
                    if (pose2->flags & ANIM_POSE_FLAG_TEX_OVERLAY) {
                        texObj = wp->texObjs[0];
                        if (texObj) {
                            if (wp->paperMtxPtr[0]) {
                                cd = wp->curPoseData;
                                animSetMaterial_ChangeTexture(cd, draw, pose2, texObj, wp->texDatas[0], *wp->paperMtxPtr[0], 1);
                            }
                        }
                    }
                }
            }
        }
    }
}

// I'm so sorry, whoever gets tasked with matching this function
// note: I detect at least 8 inlined functions here, good luck finding the separation
#ifdef TARGET_PORT
// S12 Debug ablations (ablate=pc_light, pc_tex, pc_blend, pc_tev, pc_ptype, pc_layout, pc_fan): measurement only
#define PORT_ABL(bit) if (!PC_ABL(bit))
#define PORT_PTYPE && !PC_ABL(PCA_PTYPE)
#define PORT_PC_T0 const u64 pc_tx = PC_T();
#define PORT_PC_ADD(slot) PC_ADD(slot, pc_tx);
#define PORT_FAN && !PC_ABL(PCA_FAN)
#else
#define PORT_ABL(bit)
#define PORT_PTYPE
#define PORT_FAN
#define PORT_PC_T0
#define PORT_PC_ADD(slot)
#endif
// FAKE: renderProc's per-draw pose-data read as an inline (the source notes "inlined function here"); its call-site temp gives the target wp/data register order
static inline AnimationPoseData* rpCurData(void) {
    return wp->curPoseData;
}

#ifdef TARGET_PORT
/* Switch nanim (docs/PORT_3DS_NATIVE_RENDER.md, step 3; default 0): renderProc's GXBegin fan loops replaced by one
 * retained-object draw per shape draw (port3ds/nobj.h). The material code, the matrices and the vertex description
 * and arrays stay the game's GX calls; what goes is the per-vertex index writes and their per-fan conversion.
 *   1: native. Each shape draw's topology is baked on its first draw from the file's index tables (unique
 *      (pos, nrm, clr0, tex...) tuples, the fans as one triangle list) and kept until the file is released; every
 *      frame the unique vertices are converted from the current arrays (the morphed positions and normals; colours
 *      and texture coordinates as the file has them, never written after load) and drawn with one index list.
 *   2: verify. Both draws are decoded to ordered triangle lists of converted vertices and compared (the `nobj
 *      verify` warnings, the nobj line of gxthreadstats); the GX path draws the picture.
 * Fallbacks (counted, drawn through GX): paper and paper-turn poses, poses with a GX callback, animPoseDrawShape,
 * the offscreen and shadow cameras, sets the bake refuses, and the front end's own refusals (no gximmfl, bounding box
 * armed, not shader-eligible). */
#include "port3ds/nobj.h"

typedef struct {
    const FileEntry* handle; /* the file the meshes are for (with size and shape count) */
    u32 size;
    s32 shapes;
    s32 ndraws;
    NobjMesh** mesh; /* per entry of data->draws: NULL not tried yet */
    u8* refused;     /* per entry: the bake refused it */
} NanimFile;

static s32 s_nanim = -1;     /* the switch, read on first use (0 also when the native path is not available) */
static NanimFile* s_nanim_f; /* per wp->files slot */
static s32 s_nanim_fn;
static s32 s_nanim_block;           /* animPoseDrawShape is running */
static u16* s_nanim_t;              /* tuple and count scratch (bake, verify) */
static u16* s_nanim_c;
static u32 s_nanim_tcap, s_nanim_ccap;
static const u8 s_nanim_ident = 0; /* the route's name for every native draw */

static void nanimFreeFile(NanimFile* f) {
    if (f->mesh != NULL) {
        for (s32 i = 0; i < f->ndraws; i++) {
            nobj_free_mesh(f->mesh[i]);
        }
    }
    free(f->mesh);
    free(f->refused);
    memset(f, 0, sizeof(*f));
}

/* The released file slot's meshes (animPoseFileRelease). */
static void nanimRelease(s32 fileId) {
    if (s_nanim_f != NULL && fileId >= 0 && fileId < s_nanim_fn) {
        nanimFreeFile(&s_nanim_f[fileId]);
    }
}

/* The file slot's mesh table for data, made (or made again for another file) now; NULL when out of memory. */
static NanimFile* nanimFile(s32 fileId, const AnimationPoseData* data) {
    if (s_nanim_f == NULL || s_nanim_fn != wp->totalFiles) {
        for (s32 i = 0; s_nanim_f != NULL && i < s_nanim_fn; i++) {
            nanimFreeFile(&s_nanim_f[i]);
        }
        free(s_nanim_f);
        s_nanim_fn = wp->totalFiles;
        s_nanim_f = calloc((u32)s_nanim_fn, sizeof(NanimFile));
        if (s_nanim_f == NULL) {
            s_nanim_fn = 0;
            return NULL;
        }
    }
    if (fileId < 0 || fileId >= s_nanim_fn) {
        return NULL;
    }
    NanimFile* f = &s_nanim_f[fileId];
    const FileEntry* h = wp->files[fileId].handle;
    if (f->mesh != NULL && f->handle == h && f->size == data->size && f->shapes == data->shapeCount) {
        return f;
    }
    nanimFreeFile(f);
    s32 nd = 0;
    for (s32 s = 0; s < data->shapeCount; s++) {
        s32 e = data->shapes[s].shapeDrawStart + data->shapes[s].shapeDrawCount;
        nd = e > nd ? e : nd;
    }
    f->mesh = calloc((u32)(nd > 0 ? nd : 1), sizeof(NobjMesh*));
    f->refused = calloc((u32)(nd > 0 ? nd : 1), 1);
    if (f->mesh == NULL || f->refused == NULL) {
        nanimFreeFile(f);
        return NULL;
    }
    f->handle = h;
    f->size = data->size;
    f->shapes = data->shapeCount;
    f->ndraws = nd;
    return f;
}

/* The GX path's index writes of shape draw `draw` in send order (pos, nrm, clr0, then TEX0.. as renderProc sends
 * them: TEX0 is texArrayIds[texCount - 1]), and its fan sizes, into the scratch. 0 when out of memory. */
static u32 nanimTuples(const AnimationPoseData* data, const AnimPoseShapeDraw* draw, u32* slots_out) {
    const s32 tc = draw->texCount;
    const u32 slots = 3u + (u32)tc;
    const s8* texIds = (const s8*)draw->texArrayIds;
    const AnimDrawCallEntry* dc = &data->drawCalls[draw->firstDrawCall];
    const u32 ncalls = (u32)draw->drawCallCount;
    u32 total = 0;
    for (u32 c = 0; c < ncalls; c++) {
        total += (u16)dc[c].count;
    }
    *slots_out = slots;
    if (total * slots > s_nanim_tcap || ncalls > s_nanim_ccap) {
        free(s_nanim_t);
        free(s_nanim_c);
        s_nanim_tcap = total * slots + 1024u;
        s_nanim_ccap = ncalls + 64u;
        s_nanim_t = malloc(s_nanim_tcap * sizeof(u16));
        s_nanim_c = malloc(s_nanim_ccap * sizeof(u16));
        if (s_nanim_t == NULL || s_nanim_c == NULL) {
            free(s_nanim_t);
            free(s_nanim_c);
            s_nanim_t = s_nanim_c = NULL;
            s_nanim_tcap = s_nanim_ccap = 0;
            return 0;
        }
    }
    const u32* tix[8];
    for (s32 k = 0; k < tc; k++) {
        s32 ti = texIds[tc - k - 1];
        tix[k] = data->texIndex[ti] + draw->firstIdTex[ti];
    }
    const u32* pix = data->posIndex + draw->firstIdPos;
    const u32* nix = data->nrmIndex + draw->firstIdNrm;
    const u32* cix = data->clr0Index + draw->firstIdClr0;
    u16* t = s_nanim_t;
    for (u32 c = 0; c < ncalls; c++) {
        const u32 first = (u32)dc[c].first;
        const u32 n = (u16)dc[c].count;
        s_nanim_c[c] = (u16)n;
        for (u32 v = first; v < first + n; v++) {
            /* the low 16 bits of each 32-bit entry, as the GX calls take them (ANIM_IDX16, the u16 argument) */
            *t++ = (u16)pix[v];
            *t++ = (u16)nix[v];
            *t++ = (u16)cix[v];
            for (s32 k = 0; k < tc; k++) {
                *t++ = (u16)tix[k][v];
            }
        }
    }
    return ncalls;
}

/* renderProc, after the vertex description and arrays of shape draw `draw` are set: 1 when it was drawn natively
 * (the caller skips its GX loops), 0 when the caller draws it through GX. */
/* noinline: renderProc calls it twice; LTO would otherwise copy it into renderProc's loop twice */
static __attribute__((noinline)) BOOL nanimDrawBody(const AnimationPoseData* data, const AnimPoseShapeDraw* draw) {
    if (s_nanim < 0) {
        s_nanim = plat_switch_int("nanim", plat_path_sp());
        if (s_nanim < 0 || s_nanim > 2) {
            s_nanim = 0;
        }
        if (s_nanim != 0 && !nobj_available()) {
            PLOG_W("nanim=%d: needs gximmfl (gxone=1, gxchunk); off", (int)s_nanim);
            s_nanim = 0;
        }
        if (s_nanim != 0) {
            PLOG_I("nanim=%d: characters drawn as retained objects%s", (int)s_nanim,
                   s_nanim == 2 ? " (verify: compared, drawn through GX)" : "");
        }
    }
    if (s_nanim == 0 || draw->drawCallCount <= 0) {
        return FALSE;
    }
    AnimationPose* pose = wp->curPose;
    {
        const unsigned why = (pose->typeFlags != 0 ? NOBJ_P_TYPE : 0u) | ((pose->flags & ANIM_POSE_FLAG_PERA) ? NOBJ_P_PERA : 0u) |
                             ((pose->flags & ANIM_POSE_FLAG_TEX_OVERLAY) ? NOBJ_P_OVERLAY : 0u) |
                             (data != animPoseGetBaseData(pose) ? NOBJ_P_DATA : 0u);
        /* npaper: a paper-turn pose (PERA) only changes the modeling matrix the game loads before the draw, never the
         * vertex arrays, so its shape draws take the native route like any other pose. The other tests stay. */
        if ((why & ~(unsigned)NOBJ_P_PERA) != 0) {
            nobj_note_fallback(NOBJ_F_PAPER);
            nobj_note_paper(why);
            return FALSE;
        }
    }
    if (pose->gxCallback != NULL) {
        nobj_note_fallback(NOBJ_F_GXFUNC);
        return FALSE;
    }
    if (s_nanim_block != 0) {
        nobj_note_fallback(NOBJ_F_DRAWSHAPE);
        return FALSE;
    }
    {
        CameraEntry* cur = camGetCurPtr();
        if (cur == camGetPtr(CAMERA_OFFSCREEN) || cur == camGetPtr(CAMERA_OFFSCREEN2) || cur == camGetPtr(CAMERA_SHADOW)) {
            nobj_note_fallback(NOBJ_F_OFFSCREEN);
            return FALSE;
        }
    }
    NanimFile* f = nanimFile(pose->fileId, data);
    s32 di = (s32)(draw - data->draws);
    if (f == NULL || di < 0 || di >= f->ndraws || f->refused[di]) {
        nobj_note_fallback(NOBJ_F_BAKE);
        return FALSE;
    }
    NobjMesh* m = f->mesh[di];
    if (m == NULL) {
        u32 slots, why = NOBJ_W_MEM;
        u32 ncalls = nanimTuples(data, draw, &slots);
        m = ncalls != 0 ? nobj_bake_mesh(GX_TRIANGLEFAN, s_nanim_t, slots, s_nanim_c, ncalls, &why) : NULL;
        if (m == NULL) {
            f->refused[di] = 1;
            PLOG_D("nanim: %s draw %ld not baked (%lu)", data->fileName, (long)di, (unsigned long)why);
            nobj_note_fallback(NOBJ_F_BAKE);
            return FALSE;
        }
        f->mesh[di] = m;
    }
    if (s_nanim == 2) {
        u32 slots;
        u32 ncalls = nanimTuples(data, draw, &slots);
        if (ncalls != 0) {
            nobj_verify(m, GX_VTXFMT0, s_nanim_t, s_nanim_c, ncalls);
        }
        nobj_note_fallback(NOBJ_F_VERIFY);
        return FALSE;
    }
    {
        const u64 pc_t0 = PC_T();
        NOBJ_VCHG(pose, pose->vtxArrayPos, (u32)animPoseGetBaseData(pose)->bufferPosNum * (u32)sizeof(Vec), pose->vtxArrayNrm,
                  (u32)animPoseGetBaseData(pose)->bufferNrmNum * (u32)sizeof(Vec));
        const int r = nobj_draw(m, GX_VTXFMT0, &s_nanim_ident);
        PC_ADD(PC_NOBJ, pc_t0);
        return r;
    }
}

/* nanimDrawBody with the Debug counters (posecnt=1) and the ablation ablate=pc_nat (the draw is dropped). */
static BOOL nanimDraw(const AnimationPoseData* data, const AnimPoseShapeDraw* draw) {
    if (port_pc_on <= 0 && !PC_ABL(PCA_NAT)) {
        return nanimDrawBody(data, draw);
    }
    if (PC_ABL(PCA_NAT)) {
        return TRUE;
    }
    const u64 t0 = PC_T();
    const BOOL r = nanimDrawBody(data, draw);
    PC_ADD(PC_NANIM, t0);
    PC_N(PCN_DRAWCALLS, (u32)draw->drawCallCount);
    {
        const AnimDrawCallEntry* dc = &data->drawCalls[draw->firstDrawCall];
        u32 v = 0;
        for (s32 c = 0; c < draw->drawCallCount; c++) {
            v += (u16)dc[c].count;
        }
        PC_N(PCN_GXVERTS, v);
    }
    PC_N(r ? PCN_NATIVE : PCN_GXFALL, 1);
    return r;
}
#endif
#ifdef TARGET_PORT
/* posephase=2 (verify; the switch is described at ppPose): the original order takes a sample of the marked GX words
 * before each draw. */
#include "port3ds/gx_slot.h"
#define PP_MAXD 224
static int s_pp_chk;
static u32 s_ppv_a[PP_MAXD + 2], s_ppv_ac[PP_MAXD + 2];
static u32 s_ppv_na;
static f32 s_ppv_am[PP_MAXD + 2][12]; /* debug: the node matrix at each A sample */
#define PP_POOL 2048
static u32 s_ppv_pa[PP_POOL][2], s_ppv_pao[PP_MAXD + 3], s_ppv_pan; /* the marked words of each A sample */
static void ppChkA(void) {
    if (s_ppv_na < PP_MAXD + 1) {
        s_ppv_a[s_ppv_na] = gx_slot_vsample(0, &s_ppv_ac[s_ppv_na]);
        s_ppv_pao[s_ppv_na] = s_ppv_pan;
        s_ppv_pan += gx_slot_vlast(s_ppv_pa[s_ppv_pan], PP_POOL - s_ppv_pan > 256 ? 256 : PP_POOL - s_ppv_pan);
        memcpy(s_ppv_am[s_ppv_na], *g_modeling_mtx, sizeof(Mtx));
        s_ppv_na++;
    }
}
#define PP_CHK()                           \
    do {                                   \
        if (__builtin_expect(s_pp_chk, 0)) \
            ppChkA();                      \
    } while (0)

#else
#define PP_CHK() ((void)0)
#endif
/**
 * Draws shape shapeId of the current pose: points GX at the pose's evaluated vertex positions and normals
 * and the file's colours and texture coordinates, then sends its polygons.
 */
#ifdef TARGET_PORT
/* Temporary A/B (switch zmode bit 1 (zmode=1 or 3), zbd=N: delta N * 1e-8, default 3; Debug mode; remove after the console
 * test; console_session/charz.json). The layers of a pose are coplanar or nearly so (node translations of 0 to a few
 * tenths of a unit; eyes, mouths, limbs); the GameCube's 24-bit Z with f32 vertices gives layers closer than one Z step
 * (6e-8 of depth, 0.03 units at distance 700 with near 1) the same depth and LEQUAL lets the later layer win. The PICA's
 * f24 vertex stage and depth map add 1e-8 to 3e-8 of noise per layer, so that tie breaks at random and moves with the pose.
 * Here the n-th shape of a pose is drawn n * delta of depth nearer (projection z row: p5 += n * delta, z' = z - n * delta * w,
 * a depth shift of exactly n * delta for every distance), so a tie falls to the later layer as on the GameCube. A layer
 * that is really behind an earlier one by less than n * delta (delta 3e-8 is 0.015 units at distance 700) is shown too: the
 * A/B asks whether that shows anywhere. */
static f32 s_zb_p[7];
static f32 s_zb_delta;
static int s_zb_on, s_zb_g, s_zb_cfg = -1;
static void animZBiasBegin(void) {
    if (s_zb_cfg < 0) {
        const int zm = plat_debug() ? plat_switch_int("zmode", 0) : 0;
        const int zd = plat_debug() ? plat_switch_int("zbd", 3) : 3;
        s_zb_cfg = (zm & 1) ? 1 : 0;
        s_zb_delta = (f32)zd * 1e-8f;
    }
    if (s_zb_cfg) {
        GXGetProjectionv(s_zb_p);
        s_zb_on = s_zb_p[0] == (f32)GX_PERSPECTIVE;
        s_zb_g = 0;
    }
}
static void animZBiasEnd(void) {
    if (s_zb_on) {
        s_zb_on = 0;
        GXSetProjectionv(s_zb_p);
    }
}
/* the per-shape bias of renderProc, for the phase path (one call per shape, in shape order, at the shape's replay) */
static void animZBiasShape(void) {
    if (s_zb_on) {
        f32 pjb[7];
        memcpy(pjb, s_zb_p, sizeof(pjb));
        if (s_zb_g < 40) {
            s_zb_g++;
        }
        pjb[5] += (f32)s_zb_g * s_zb_delta;
        GXSetProjectionv(pjb);
    }
}
#endif
static void renderProc(s32 shapeId, s32 unused) {
#ifdef TARGET_PORT
    const u64 pc_trp = PC_T();
    PC_N(PCN_RPCALL, shapeId != -1);
#endif
    AnimationPoseData* cd;
    s32 texIndex;
    int i;
    AnimationPose* pose;
    AnimPoseShape *shapes, *shape;
    AnimPoseShapeDraw *draws, *draw;
    s32 dispMode, drawId;
    s32 posFirstVtx, nrmFirstVtx, clr0FirstVtx;

    BOOL texChange1, check1, texChange2, check2;
    Vec *posVtxPtr, *nrmVtxPtr;

    int j, k, l, k2, jj;

    // stack variables
    s32 clr0VtxSize, posVtxSize, nrmVtxSize;
    s32 drawCount;
    Mtx camMtx, invCamMtx;
    Vec lightPos, lightPos2;

    if (shapeId != -1) {
        GXColor* clr0VtxPtr;
        u16 count;
        AnimationPoseData* data;
        GXTexObj* texObj;
        CameraEntry* camera;
        s32 index;
#ifdef TARGET_PORT
        const u64 pc_tm = PC_T();
        if (!PC_ABL(PCA_MTX)) {
#endif
#if VERSION <= VERSION_DEMO_JP
        Mtx* model = g_modeling_mtx;
        camera = camGetCurPtr();
        MTXConcat(camera->view, *model, camMtx);
        GXLoadPosMtxImm(camMtx, 0);
        MTXInverse(camMtx, invCamMtx);
        MTXTranspose(invCamMtx, camMtx);
        GXLoadNrmMtxImm(camMtx, 0);
#else
        camera = camGetCurPtr();
        GPL(GPS_A_SETUP); // gameprof: the matrix steps below end their own segments
        MTXConcat(camera->view, *g_modeling_mtx, camMtx);
        GPL(GPS_A_MTX);
        GXLoadPosMtxImm(camMtx, 0);
        GPL(GPS_A_LOAD);
#ifdef TARGET_PORT
        PSMTXIdentity(invCamMtx); // a singular matrix (a zero-scale node) leaves the output as it is: the stack garbage went to GX
#endif
        MTXInvXpose(camMtx, invCamMtx);
        GPL(GPS_A_MTX);
        GXLoadNrmMtxImm(invCamMtx, 0);
#endif
#ifdef TARGET_PORT
        }
        PC_ADD(PC_RPMTX, pc_tm);
#endif
        GXSetCurrentMtx(0);
        GPL(GPS_A_LOAD);
#ifdef TARGET_PORT
        if (s_zb_on) {
            /* Temporary A/B (switch zmode bit 1, Debug mode; remove after the console test): see animZBiasBegin. */
            f32 pjb[7];
            memcpy(pjb, s_zb_p, sizeof(pjb));
            if (s_zb_g < 40) {
                s_zb_g++;
            }
            pjb[5] += (f32)s_zb_g * s_zb_delta;
            GXSetProjectionv(pjb);
        }
#endif
#ifdef TARGET_PORT
        {
            /* Temporary measurement (switch zlog2=N, Debug mode; remove after the console test): per pose group, the eye
             * position of its node origin and the depth that origin gets in f32 and with the f24 steps the PICA takes. */
            static int s_zl2 = -1, s_zl2n;
            if (s_zl2 < 0) {
                s_zl2 = plat_debug() ? plat_switch_int("zlog2", 0) : 0;
            }
            if (s_zl2 > 0 && s_zl2n < s_zl2) {
                f32 pj[7];
                GXGetProjectionv(pj);
                if (pj[0] == (f32)GX_PERSPECTIVE) {
                    s_zl2n++;
                    f32 ze = camMtx[2][3];
                    f32 zc = pj[5] * ze + pj[6], wc = -ze;
                    u32 bz, bw;
                    memcpy(&bz, &zc, 4);
                    memcpy(&bw, &wc, 4);
                    bz &= 0xFFFFFF80u;
                    bw &= 0xFFFFFF80u;
                    f32 z24, w24;
                    memcpy(&z24, &bz, 4);
                    memcpy(&w24, &bw, 4);
                    PLOG_I("zlog2: n %d pose %d grp %d w %.5f d32 %.9f d24 %.9f | model %.4f %.4f %.4f | eye %.4f %.4f", s_zl2n,
                           (int)(wp->curPose - wp->poses), (int)shapeId, (double)wc, 1.0 + (double)zc / (double)wc,
                           1.0 + (double)z24 / (double)w24, (double)(*g_modeling_mtx)[0][3], (double)(*g_modeling_mtx)[1][3],
                           (double)(*g_modeling_mtx)[2][3], (double)camMtx[0][3], (double)camMtx[1][3]);
                    PLOG_I("zlog2m: n %d %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g p %.9g %.9g", s_zl2n,
                           (double)camMtx[0][0], (double)camMtx[0][1], (double)camMtx[0][2], (double)camMtx[0][3],
                           (double)camMtx[1][0], (double)camMtx[1][1], (double)camMtx[1][2], (double)camMtx[1][3],
                           (double)camMtx[2][0], (double)camMtx[2][1], (double)camMtx[2][2], (double)camMtx[2][3],
                           (double)pj[5], (double)pj[6]);
                }
            }
        }
#endif

        data = wp->curPoseData;
        shapes = data->shapes;
        draws = data->draws;
        shape = &shapes[shapeId];
        dispMode = shape->dispMode;
        drawId = shape->shapeDrawStart;
        posFirstVtx = shape->vtxPos.first;
        nrmFirstVtx = shape->vtxNrm.first;
        clr0FirstVtx = shape->vtxClr0.first;
        drawCount = shape->shapeDrawCount;
        draw = &draws[drawId];

        if ((dispMode == 0 && wp->currDispMode == 2) || dispMode == wp->currDispMode ||
            wp->curPose->materialColor.a != 0xFF || wp->curPose->materialColor2.a != 0xFF) {
            f32* buffer;
            s32 firstDrawId;
            f32* texVtxIndices[8];
            animSetCullMode(shape->cullMode);
            data = wp->curPoseData;
            clr0VtxSize = (s32)sizeof(GXColor) * clr0FirstVtx;
            buffer = data->texVtxBuffer;
            texVtxIndices[0] = &buffer[2 * shape->vtxTex[0].first];
            texVtxIndices[1] = &buffer[2 * shape->vtxTex[1].first];
            texVtxIndices[2] = &buffer[2 * shape->vtxTex[2].first];
            texVtxIndices[3] = &buffer[2 * shape->vtxTex[3].first];
            texVtxIndices[4] = &buffer[2 * shape->vtxTex[4].first];
            texVtxIndices[5] = &buffer[2 * shape->vtxTex[5].first];
            texVtxIndices[6] = &buffer[2 * shape->vtxTex[6].first];
            texVtxIndices[7] = &buffer[2 * shape->vtxTex[7].first];
            posVtxSize = (s32)sizeof(Vec) * posFirstVtx;
            nrmVtxSize = (s32)sizeof(Vec) * nrmFirstVtx;

            for (i = 0; i < drawCount; i++, draw++) {
                int tc2;
                s32 texCount;
                s8* texIds;
                s32 drawCallCount;
                s32 posFirstId;
                s32 nrmFirstId;
                s32 clr0FirstId;
                s32* firstId;
                AnimDrawCallEntry* drawCall;
                texCount = draw->texCount;
#ifdef TARGET_PORT
                PC_N(PCN_DRAWS, 1);
                const u64 pc_tmat = PC_T();
#define PORT_PC_MAT && !PC_ABL(PCA_MAT)
#else
#define PORT_PC_MAT
#endif
                if ((u32)wp->curPose->disableDraw == 0 PORT_PC_MAT) {
#ifdef TARGET_PORT
                    PC_N(PCN_DRAWSMAT, 1);
#endif
                    GPL(GPS_A_SETUP); // gameprof: cull mode, vertex pointers (first draw) or the previous draw's tail
                    lightPos = (Vec){0.0f, 0.0f, 0.0f};
                    {
                    PORT_PC_T0
                    PORT_ABL(PCA_LIGHT) {
                    MTXMultVec(*g_modeling_mtx, &lightPos, &lightPos);
                    lightPos2 = lightPos;
                    mapSetMaterialLight(wp->curPose->materialLightFlag, lightPos2);
                    }
                    PORT_PC_ADD(PC_LIGHTT)
                    }
                    GPL(GPS_A_LIGHT);
                    {
                    PORT_PC_T0
                    PORT_ABL(PCA_TEX)
                    animSetMaterial_Texture(draw->texCount, draw->texDataIds, wp->curPoseData->texData,
                                            wp->curPose->texAnimEntries, wp->curPoseData->texBindCount,
                                            wp->curPoseData->texBinds,
                                            &wp->textures[wp->files[wp->curPose->fileId].textureId]);
                    PORT_PC_ADD(PC_TEXT)
                    }
                    GPL(GPS_A_TEX);
                    {
                    PORT_PC_T0
                    PORT_ABL(PCA_BLEND) {
                    mapSetMaterialLastStageBlend(wp->curPose->materialFlag, wp->curPose->materialColor,
                                                 wp->curPose->materialColor2);
                    camera = camGetPtr(CAMERA_3D);
                    if (camGetCurPtr() == camera) {
                        mapSetMaterialFog();
                    }
                    }
                    PORT_PC_ADD(PC_BLENDT)
                    }
                    GPL(GPS_A_BLEND);
                    {
                    PORT_PC_T0
                    PORT_ABL(PCA_TEV)
                    mapSetMaterialTev(texCount, draw->drawMode, wp->curPose->materialFlag, *g_modeling_mtx);
                    PORT_PC_ADD(PC_TEVT)
                    }
                    GPL(GPS_A_TEV);
                }
#ifdef TARGET_PORT
                PC_ADD(PC_RPMAT, pc_tmat);
#endif
                pose = wp->curPose;
                if ((u32)pose->typeFlags != 0 PORT_PTYPE) {
                    GXTexObj* currTexObj;
                    cd = wp->curPoseData;
                    texChange1 = animSetMaterial_ChangeTexture(cd, draw, pose, wp->texObjs[0], wp->texDatas[0], *wp->paperMtxPtr[0], 1);
                    check1 = texChange1;
                    if (!texChange1) {
                        cd = wp->curPoseData;
                        pose = wp->curPose;
                        texChange2 = animSetMaterial_ChangeTexture(cd, draw, pose, wp->texObjs[1], wp->texDatas[1], *wp->paperMtxPtr[1], 2);
                        check1 = texChange2;
                        check2 = texChange2;
                    } else {
                        check2 = FALSE;
                    }

                    if (check1 && (texChange1 && (s32)wp->paperTexMode0 == 0 || check2 && (s32)wp->paperTexMode1 == 0) && !draw->drawMode) {
                        GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_RASA);
                    }
                    if (check1 && !draw->drawMode) {
                        currTexObj = wp->curTexObj;
                        if (currTexObj) {
                            smartTexObj(currTexObj, wp->curTexData);
                            if (wp->currDispMode != 3) {
                                GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
                                GXSetBlendMode(GX_BM_NONE, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
                                GXSetZCompLoc(GX_FALSE);
                                GXSetAlphaCompare(GX_GEQUAL, 0x80u, GX_AOP_OR, GX_NEVER, 0);
                            }
                            texObj = wp->texObjs[texChange1 == 0];
                            if (texObj) {
                                GXLoadTexObj(texObj, GX_TEXMAP0);
                                GXSetTexCoordGen2(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_TEXMTX0, GX_FALSE,
                                                  GX_PTIDENTITY);
                                GXLoadTexMtxImm(*wp->paperMtxPtr[!texChange1], GX_TEXMTX0, GX_MTX2x4);
                            }
                            GXLoadTexObj(currTexObj, GX_TEXMAP1);
                            GXSetTexCoordGen2(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX0, GX_TEXMTX1, GX_FALSE,
                                              GX_PTIDENTITY);
                            GXLoadTexMtxImm(*wp->paperMtxPtr[2], GX_TEXMTX1, GX_MTX2x4);
                            mapSetMaterialTev(2, 12, wp->curPose->materialFlag, *g_modeling_mtx);
                        }
                    }
                }

                {
                    AnimationPose* pose2;
                    pose2 = wp->curPose;
                    if (pose2->flags & ANIM_POSE_FLAG_TEX_OVERLAY) {
                        texObj = wp->texObjs[0];
                        if (texObj) {
                            if (wp->paperMtxPtr[0]) {
                                cd = wp->curPoseData;
                                animSetMaterial_ChangeTexture(cd, draw, pose2, texObj, wp->texDatas[0], *wp->paperMtxPtr[0], 1);
                            }
                        }
                    }
                }

                GPL(GPS_A_PAPER);
                texIds = (s8*)draw->texArrayIds;
                firstId = draw->firstIdTex;
                data = rpCurData();
                drawCall = &data->drawCalls[draw->firstDrawCall];
                tc2 = draw->texCount;
                drawCallCount = draw->drawCallCount;
                clr0VtxPtr = (GXColor*)((u8*)data->clr0VtxBuffer + clr0VtxSize);
                posFirstId = draw->firstIdPos;
                nrmFirstId = draw->firstIdNrm;
                clr0FirstId = draw->firstIdClr0;

                if ((s32)wp->useFloatScratch != 0) {
                    posVtxPtr = (Vec*)((u8*)wp->vtxArrayPos + posVtxSize);
                    nrmVtxPtr = (Vec*)((u8*)wp->vtxArrayNrm + nrmVtxSize);
                } else {
                    pose = wp->curPose;
                    posVtxPtr = (Vec*)((u8*)pose->vtxArrayPos + posVtxSize);
                    nrmVtxPtr = (Vec*)((u8*)pose->vtxArrayNrm + nrmVtxSize);
                }
#ifdef TARGET_PORT
                // npcmemo: the 13 layout calls, or none when the GX state already holds this layout (gx_memo.c, GXMEMO_LAYOUT)
                const u64 pc_tl = PC_T();
                {
                    u32 lkey[3 + 8];
                    u32 ln = 0;
                    lkey[ln++] = (u32)(uintptr_t)posVtxPtr;
                    lkey[ln++] = (u32)(uintptr_t)nrmVtxPtr;
                    lkey[ln++] = (u32)(uintptr_t)clr0VtxPtr;
                    if (tc2 >= 0 && tc2 <= 8) {
                        for (jj = 0; jj < tc2; jj++) {
                            lkey[ln++] = (u32)(uintptr_t)texVtxIndices[texIds[tc2 - jj - 1]];
                        }
                    }
                    const int lm = (tc2 >= 0 && tc2 <= 8) ? gx_memo_enter(GXMEMO_LAYOUT, lkey, ln) : GXMEMO_OFF;
                    if (lm != GXMEMO_SKIP && !PC_ABL(PCA_LAYOUT)) {
                        GXClearVtxDesc();
                        GXSetVtxDesc(GX_VA_POS, GX_INDEX16);
                        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
                        GXSetArray(GX_VA_POS, posVtxPtr, sizeof(Vec));
                        GXSetVtxDesc(GX_VA_NRM, GX_INDEX16);
                        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
                        GXSetArray(GX_VA_NRM, nrmVtxPtr, sizeof(Vec));
                        GXSetVtxDesc(GX_VA_CLR0, GX_INDEX16);
                        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
                        GXSetArray(GX_VA_CLR0, clr0VtxPtr, sizeof(GXColor));
                        for (jj = 0; jj < tc2; jj++) {
                            GXSetVtxDesc(GX_VA_TEX0 + jj, GX_INDEX16);
                            GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0 + jj, GX_TEX_ST, GX_F32, 0);
                            GXSetArray(GX_VA_TEX0 + jj, texVtxIndices[texIds[tc2 - jj - 1]], sizeof(f32) * 2);
                        }
                        if (lm == GXMEMO_RUN) {
                            gx_memo_leave(GXMEMO_LAYOUT, lkey, ln);
                        }
                    }
                }
                PC_ADD(PC_RPLAY, pc_tl);
                GPL(GPS_A_LAYOUT);
                if (tc2 == 1) { // just use texIndex[0]
#else
                GXClearVtxDesc();
                GXSetVtxDesc(GX_VA_POS, GX_INDEX16);
                GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
                GXSetArray(GX_VA_POS, posVtxPtr, sizeof(Vec));
                GXSetVtxDesc(GX_VA_NRM, GX_INDEX16);
                GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
                GXSetArray(GX_VA_NRM, nrmVtxPtr, sizeof(Vec));
                GXSetVtxDesc(GX_VA_CLR0, GX_INDEX16);
                GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
                GXSetArray(GX_VA_CLR0, clr0VtxPtr, sizeof(GXColor));

                if (tc2 == 1) { // just use texIndex[0]
                    GXSetVtxDesc(GX_VA_TEX0, GX_INDEX16);
                    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
                    GXSetArray(GX_VA_TEX0, texVtxIndices[texIds[0]], sizeof(f32) * 2);
#endif
#ifdef TARGET_PORT
                    PP_CHK();
                    if (nanimDraw(data, draw)) {
                        GPL(GPS_A_DRAW);
                        continue;
                    }
#endif
#ifdef TARGET_PORT
                    const u64 pc_tg = PC_T();
#endif
                    for (j = 0; j < drawCallCount PORT_FAN; j++, drawCall++) {
                        u16 *posIndexPtr, *nrmIndexPtr, *clr0IndexPtr, *texIndexPtr;
                        firstDrawId = drawCall->first;
                        data = wp->curPoseData;
                        count = (u16)drawCall->count;
                        posIndexPtr = (u16*)(data->posIndex + (firstDrawId + posFirstId)) + 1;
                        nrmIndexPtr = (u16*)(data->nrmIndex + (firstDrawId + nrmFirstId)) + 1;
                        clr0IndexPtr = (u16*)(data->clr0Index + (firstDrawId + clr0FirstId)) + 1;
                        texIndexPtr = (u16*)(data->texIndex[texIds[0]] + (firstDrawId + firstId[texIds[0]])) + 1;
                        GXBegin(GX_TRIANGLEFAN, GX_VTXFMT0, count);
                        for (k = count; k > 0; k--) {
                            GXPosition1x16(ANIM_IDX16(posIndexPtr));
                            posIndexPtr += 2;
                            GXNormal1x16(ANIM_IDX16(nrmIndexPtr));
                            nrmIndexPtr += 2;
                            GXColor1x16(ANIM_IDX16(clr0IndexPtr));
                            clr0IndexPtr += 2;
                            GXTexCoord1x16(ANIM_IDX16(texIndexPtr));
                            texIndexPtr += 2;
                        }
                    }
#ifdef TARGET_PORT
                    PC_ADD(PC_GXLOOP, pc_tg);
#endif
                    GPL(GPS_A_DRAW);
                } else { // enumerate texIndex
#ifndef TARGET_PORT
                    for (jj = 0; jj < tc2; jj++) {
                        GXSetVtxDesc(GX_VA_TEX0 + jj, GX_INDEX16);
                        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0 + jj, GX_TEX_ST, GX_F32, 0);
                        GXSetArray(GX_VA_TEX0 + jj, texVtxIndices[texIds[tc2 - jj - 1]], sizeof(f32) * 2);
                    }
#endif
#ifdef TARGET_PORT
                    PP_CHK();
                    if (nanimDraw(data, draw)) {
                        GPL(GPS_A_DRAW);
                        continue;
                    }
#endif
#ifdef TARGET_PORT
                    const u64 pc_tg2 = PC_T();
#endif
                    for (jj = 0; jj < drawCallCount PORT_FAN; jj++, drawCall++) {
                        s32 fd2;
                        u16 cnt2;
                        u16 *posIndexPtr, *nrmIndexPtr, *clr0IndexPtr;
                        fd2 = drawCall->first;
                        data = wp->curPoseData;
                        cnt2 = (u16)drawCall->count;
                        posIndexPtr = (u16*)(data->posIndex + (fd2 + posFirstId)) + 1;
                        nrmIndexPtr = (u16*)(data->nrmIndex + (fd2 + nrmFirstId)) + 1;
                        clr0IndexPtr = (u16*)(data->clr0Index + (fd2 + clr0FirstId)) + 1;
                        GXBegin(GX_TRIANGLEFAN, GX_VTXFMT0, cnt2);
                        for (k2 = 0; k2 < cnt2; k2++, posIndexPtr += 2, nrmIndexPtr += 2, clr0IndexPtr += 2) {
                            GXPosition1x16(ANIM_IDX16(posIndexPtr));
                            GXNormal1x16(ANIM_IDX16(nrmIndexPtr));
                            GXColor1x16(ANIM_IDX16(clr0IndexPtr));
                            for (l = tc2, index = 0; l > 0; l--, index++) {
                                texIndex = texIds[(u32)(tc2 - index - 1)];
                                GXTexCoord1x16((&wp->curPoseData->texIndex[texIndex][fd2 + firstId[texIndex]])[k2]);
                            }
                        }
                    }
#ifdef TARGET_PORT
                    PC_ADD(PC_GXLOOP, pc_tg2);
#endif
                    GPL(GPS_A_DRAW);
                }
            }
        }
    }
#ifdef TARGET_PORT
    PC_ADD(PC_RP, pc_trp);
#endif
}

// dispProc

static void materialProc(s32 shapeId, s32 xluStage);

#ifdef TARGET_PORT
/* The Vivian arm of dispProc (rare: only Vivian's sisters' pose), outlined (docs/PORT_3DS_ICACHE_CORE0.md, option A). The same code. */
static __attribute__((noinline, cold)) void dispProcVivian(AnimationPose* pose, AnimPoseGroup* group, s32 xluStage) {
    Mtx* m;
    MtxPtr mat;
    f32* speed;
    f32 offA, offB;
    int i, j;
    s32 type;

    offB = offA = 0.0f;
    type = pose->vivianType;
    speed = (f32*)vivihimoData[type] + pose->animId * 2;
    m = g_modeling_mtx;
    mat = pose->matrix;
    switch (type) {
#if VERSION <= VERSION_DEMO_JP
        case 1:
            offA = -2.0f;
            offB = 2.0f;
            break;
        case 2:
            offA = -3.0f;
            offB = 1.0f;
            break;
        case 3:
            offA = -1.0f;
            offB = 1.0f;
            break;
#else
        case 1:
            offA = -2.0f;
            offB = 0.5f;
            break;
        case 2:
            offA = -3.0f;
            offB = 0.5f;
            break;
        case 3:
            offA = -1.0f;
            offB = 0.5f;
            break;
#endif
    }
    materialProc(group->shapeId, xluStage);
    vivihimo(*m, mat, speed[0], speed[1], offA, offB);
    wp->curPose->flags &= ~ANIM_POSE_FLAG_VIVIAN;
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) {
            mat[i][j] += 0.04f * ((*m)[i][j] - mat[i][j]);
        }
    }
}
#endif

/**
 * Walks the pose's group tree from groupId (children, then siblings) and draws each visible group:
 * pushes its node matrix, sets up its material and draws its shape.
 * Vivian, Marilyn and Beldam's hair and tail chains are bent towards their movement on the way.
 */
static void dispProc(s32 parentId, s32 groupId, s32 xluStage, s32 nextKeyframe, f32 blend) {
    AnimPoseGroup* group;
    AnimPoseGroup* parent;
    AnimPoseNode* node;
    AnimationPose* pose;
    AnimationPoseData* data;
    f32 sx, sy, sz;

    if (groupId == -1) {
        return;
    }
    pose = wp->curPose;
    data = wp->curPoseData;
    group = &data->groups[groupId];
#ifdef TARGET_PORT
    PC_N(PCN_GROUPS, 1);
#endif
    if (pose->groupVisibility[group->visibilityId]) {
#ifdef TARGET_PORT
        PC_N(PCN_GROUPSVIS, 1);
        const u64 pc_tn = PC_T();
#endif
#ifdef TARGET_PORT
        const int gps_o = port_gp_on > 0 ? port_gp_sub_begin(1) : 0; // gameprof sub-scopes (a.* rows): one region per node
#endif
        pose = wp->curPose;
        node = (AnimPoseNode*)((u32*)pose->nodes + group->nodeId);
        if (group->useSSC) {
            if (parentId == -1) {
                sx = sy = sz = 1.0f;
            } else {
                parent = &data->groups[parentId];
                if (!parent->useSSC) {
                    sx = sy = sz = 1.0f;
                } else {
                    AnimPoseNode* pnode = (AnimPoseNode*)((u32*)pose->nodes + parent->nodeId);
                    sx = pnode->scale.x;
                    sy = pnode->scale.y;
                    sz = pnode->scale.z;
                }
            }
            pushGXModelMtx_JointNode__(node, sx, sy, sz);
        } else {
            pushGXModelMtx_TransformNode__(node);
        }
#ifdef TARGET_PORT
        PC_ADD(PC_NODE, pc_tn);
        GPL(GPS_A_NODE);
#endif
        if (wp->curPose->flags & ANIM_POSE_FLAG_WORLD_POSITIONS) {
            Vec pos = {0.0f, 0.0f, 0.0f};
            pos.x = (*g_modeling_mtx)[0][3];
            pos.y = (*g_modeling_mtx)[1][3];
            pos.z = (*g_modeling_mtx)[2][3];
            (*wp->curPose->worldPositions)[groupId] = pos;
        }
        if (wp->curPose->flags & ANIM_POSE_FLAG_WORLD_MATRICES) {
            PSMTXCopy(*g_modeling_mtx, (*wp->curPose->worldMatrices)[groupId]);
        }
        pose = wp->curPose;
        if (pose->flags & ANIM_POSE_FLAG_VIVIAN && groupId == pose->vivianGroupNo[0]) {
#ifdef TARGET_PORT
            dispProcVivian(pose, group, xluStage);
#else
            Mtx* m;
            MtxPtr mat;
            f32* speed;
            f32 offA, offB;
            int i, j;
            s32 type;

            offB = offA = 0.0f;
            type = pose->vivianType;
            speed = (f32*)vivihimoData[type] + pose->animId * 2;
            m = g_modeling_mtx;
            mat = pose->matrix;
            switch (type) {
#if VERSION <= VERSION_DEMO_JP
                case 1:
                    offA = -2.0f;
                    offB = 2.0f;
                    break;
                case 2:
                    offA = -3.0f;
                    offB = 1.0f;
                    break;
                case 3:
                    offA = -1.0f;
                    offB = 1.0f;
                    break;
#else
                case 1:
                    offA = -2.0f;
                    offB = 0.5f;
                    break;
                case 2:
                    offA = -3.0f;
                    offB = 0.5f;
                    break;
                case 3:
                    offA = -1.0f;
                    offB = 0.5f;
                    break;
#endif
            }
            materialProc(group->shapeId, xluStage);
            vivihimo(*m, mat, speed[0], speed[1], offA, offB);
            wp->curPose->flags &= ~ANIM_POSE_FLAG_VIVIAN;
            for (i = 0; i < 3; i++) {
                for (j = 0; j < 3; j++) {
                    mat[i][j] += 0.04f * ((*m)[i][j] - mat[i][j]);
                }
            }
#endif
        } else {
            if (pose->dispCallback) {
                ((void (*)(void*, s32, Mtx*))pose->dispCallback)(pose->dispUserDataCallback, groupId, g_modeling_mtx);
            }
#ifdef TARGET_PORT
            GPL(GPS_A_DISPCB);
#endif
            renderProc(group->shapeId, xluStage);
#ifdef TARGET_PORT
            if (gps_o) {
                port_gp_sub_end(); // the region ends before the child nodes' own
            }
#endif
            dispProc(groupId, group->childGroupId, xluStage, nextKeyframe, blend);
        }
#ifdef TARGET_PORT
        if (gps_o) {
            port_gp_sub_end(); // (the Vivian arm)
        }
#endif
        g_modeling_mtx_lv--;
        g_modeling_mtx = &g_modeling_mtx_stack[g_modeling_mtx_lv];
    }
    dispProc(groupId, group->brotherGroupId, xluStage, nextKeyframe, blend);
}

#ifdef TARGET_PORT
/* Switch posephase (TEMPORARY, Debug mode only; docs/PORT_3DS_ICACHE_CORE0.md, section 13). The pose draw path run
 * phase by phase over the shapes and draws of one pose instead of shape by shape, so the code of one step stays in
 * the L1 I-cache while it loops:
 *   0 (default) the original order (dispProc, renderProc).
 *   1 phase order: W walk the group tree (node matrices) into a table of shapes; M the camera matrices and the light
 *     position per shape; T the vertex pointers per draw (all pure compute, no GX call); then per batch of items the
 *     emit steps MTX (matrix loads, cull), LB (light, last-stage blend and fog), TEX, TEV, PAPER (or TEX, TEV, PAPER
 *     together for a paper pose: their setters overlap), LAYOUT, each over the whole batch with the GX calls captured
 *     into slots (port3ds/gx_slot.h), then the batch replays: slots applied in item order, the draw of each item live.
 *   2 verify: phase order as a dry run (no draw), the state put back, the original order with a sample of the marked
 *     GX words at every draw point; the samples are compared (`posephase` log lines).
 * Not taken (the original order runs): a dispCallback, the Vivian chain, recording GX modes, posecost counters, and
 * a pose with more than PP_MAXU shapes or PP_MAXD draws. */
#define PP_MAXU 96
#define PP_B 24 /* items per batch */
#define PP_UNIT 0x8000u
#define PP_S(k, kind) (((k) % PP_B) * 8u + (kind))
enum { PPK_LIGHT, PPK_TEX, PPK_BLEND, PPK_TEV, PPK_PAPER, PPK_LAYOUT, PPK_RES, PPK_MTX };

typedef struct {
    AnimPoseShape* shape;
    f32* texVtx[8];
    s32 clr0Size, posSize, nrmSize;
    Mtx model;
} PpUnit;
typedef struct {
    AnimPoseShapeDraw* draw;
    u32 unit;
} PpDraw;

static s32 s_pp = -1;
static PpUnit s_ppu[PP_MAXU];
static PpDraw s_ppd[PP_MAXD];
static u16 s_ppi[PP_MAXU + PP_MAXD];
static u32 s_ppnu, s_ppnd, s_ppni;
static int s_pp_dry; /* verify: the draw steps take a sample */
static u32 s_ppv_b[PP_MAXD + 2], s_ppv_bc[PP_MAXD + 2];
static u32 s_ppv_pb[PP_POOL][2], s_ppv_pbo[PP_MAXD + 3], s_ppv_pbn;
static f32 s_ppv_bm[PP_MAXD + 2][12];
static u32 s_ppv_nb, s_ppv_fa, s_ppv_fb;
static struct {
    u32 poses, batches, items, fallback, checks, mism, endmis, ctrmis;
} s_ppst;

static void ppInit(void) {
    s_pp = plat_switch_int("posephase", 0);
    if (s_pp < 0 || s_pp > 2) {
        s_pp = 0;
    }
    if (s_pp != 0) {
        PLOG_I("posephase=%d: the pose draw path in phase order%s", (int)s_pp, s_pp == 2 ? " (verify)" : "");
    }
}

/* ---- compute phases (no GX call) ---- */

/* W: the group tree as dispProc walks it (same order, same parent argument for the brothers), a table row per shape */
static BOOL ppWalk(s32 parentId, s32 groupId) {
    AnimPoseGroup* group;
    AnimPoseNode* node;
    AnimationPose* pose;
    AnimationPoseData* data;
    f32 sx, sy, sz;

    if (groupId == -1) {
        return TRUE;
    }
    pose = wp->curPose;
    data = wp->curPoseData;
    group = &data->groups[groupId];
    if (pose->groupVisibility[group->visibilityId]) {
        node = (AnimPoseNode*)((u32*)pose->nodes + group->nodeId);
        if (group->useSSC) {
            if (parentId == -1) {
                sx = sy = sz = 1.0f;
            } else {
                AnimPoseGroup* parent = &data->groups[parentId];
                if (!parent->useSSC) {
                    sx = sy = sz = 1.0f;
                } else {
                    AnimPoseNode* pnode = (AnimPoseNode*)((u32*)pose->nodes + parent->nodeId);
                    sx = pnode->scale.x;
                    sy = pnode->scale.y;
                    sz = pnode->scale.z;
                }
            }
            pushGXModelMtx_JointNode__(node, sx, sy, sz);
        } else {
            pushGXModelMtx_TransformNode__(node);
        }
        if (wp->curPose->flags & ANIM_POSE_FLAG_WORLD_POSITIONS) {
            Vec pos = {0.0f, 0.0f, 0.0f};
            pos.x = (*g_modeling_mtx)[0][3];
            pos.y = (*g_modeling_mtx)[1][3];
            pos.z = (*g_modeling_mtx)[2][3];
            (*wp->curPose->worldPositions)[groupId] = pos;
        }
        if (wp->curPose->flags & ANIM_POSE_FLAG_WORLD_MATRICES) {
            PSMTXCopy(*g_modeling_mtx, (*wp->curPose->worldMatrices)[groupId]);
        }
        if (group->shapeId != -1) {
            if (s_ppnu >= PP_MAXU) {
                return FALSE;
            }
            PpUnit* u = &s_ppu[s_ppnu];
            AnimPoseShape* shape = &data->shapes[group->shapeId];
            const AnimPoseShapeDraw* draw0 = &data->draws[shape->shapeDrawStart];
            const s32 dispMode = shape->dispMode;
            u->shape = shape;
            PSMTXCopy(*g_modeling_mtx, u->model);
            f32* buffer = data->texVtxBuffer;
            for (int i = 0; i < 8; i++) {
                u->texVtx[i] = &buffer[2 * shape->vtxTex[i].first];
            }
            u->clr0Size = (s32)sizeof(GXColor) * shape->vtxClr0.first;
            u->posSize = (s32)sizeof(Vec) * shape->vtxPos.first;
            u->nrmSize = (s32)sizeof(Vec) * shape->vtxNrm.first;
            s_ppi[s_ppni++] = (u16)(PP_UNIT | s_ppnu);
            if ((dispMode == 0 && wp->currDispMode == 2) || dispMode == wp->currDispMode ||
                wp->curPose->materialColor.a != 0xFF || wp->curPose->materialColor2.a != 0xFF) {
                const s32 n = shape->shapeDrawCount;
                if (s_ppnd + (u32)n > PP_MAXD) {
                    return FALSE;
                }
                for (s32 i = 0; i < n; i++) {
                    s_ppd[s_ppnd].draw = (AnimPoseShapeDraw*)&draw0[i];
                    s_ppd[s_ppnd].unit = s_ppnu;
                    s_ppi[s_ppni++] = (u16)s_ppnd;
                    s_ppnd++;
                }
            }
            s_ppnu++;
        }
        if (!ppWalk(groupId, group->childGroupId)) {
            return FALSE;
        }
        g_modeling_mtx_lv--;
        g_modeling_mtx = &g_modeling_mtx_stack[g_modeling_mtx_lv];
    }
    return ppWalk(groupId, group->brotherGroupId);
}

/* ---- emit steps, one loop each (the GX calls of item k go to slot PP_S(k, kind)) ---- */

#define PP_ITEM_LOOP(lo, hi) for (u32 k = (lo); k < (hi); k++)

static __attribute__((noinline)) void ppEmitMtx(u32 lo, u32 hi) {
    PP_ITEM_LOOP(lo, hi) {
        if (!(s_ppi[k] & PP_UNIT)) {
            continue;
        }
        PpUnit* u = &s_ppu[s_ppi[k] & ~PP_UNIT];
        Mtx cam, inv;
        MTXConcat(camGetCurPtr()->view, u->model, cam);
        GPL(GPS_A_MTX);
        PSMTXIdentity(inv); // as renderProc: a singular matrix leaves the output as it is
        gx_slot_open(PP_S(k, PPK_MTX));
        GXLoadPosMtxImm(cam, 0);
        GPL(GPS_A_LOAD);
        MTXInvXpose(cam, inv);
        GPL(GPS_A_MTX);
        GXLoadNrmMtxImm(inv, 0);
        GXSetCurrentMtx(0);
        GPL(GPS_A_LOAD);
        const AnimPoseShape* shape = u->shape;
        const s32 dispMode = shape->dispMode;
        if ((dispMode == 0 && wp->currDispMode == 2) || dispMode == wp->currDispMode ||
            wp->curPose->materialColor.a != 0xFF || wp->curPose->materialColor2.a != 0xFF) {
            animSetCullMode(shape->cullMode);
        }
        gx_slot_close();
        GPL(GPS_A_SETUP);
    }
}

static __attribute__((noinline)) void ppEmitLB(u32 lo, u32 hi) {
    if ((u32)wp->curPose->disableDraw != 0) {
        return;
    }
    PP_ITEM_LOOP(lo, hi) {
        if (s_ppi[k] & PP_UNIT) {
            continue;
        }
        const PpDraw* d = &s_ppd[s_ppi[k]];
        gx_slot_open(PP_S(k, PPK_LIGHT)); /* light and blend in one slot (no setter overlap, 13.2) */
        Vec lp = {0.0f, 0.0f, 0.0f};
        MTXMultVec(s_ppu[d->unit].model, &lp, &lp);
        mapSetMaterialLight(wp->curPose->materialLightFlag, lp);
        GPL(GPS_A_LIGHT);
        mapSetMaterialLastStageBlend(wp->curPose->materialFlag, wp->curPose->materialColor, wp->curPose->materialColor2);
        if (camGetCurPtr() == camGetPtr(CAMERA_3D)) {
            mapSetMaterialFog();
        }
        gx_slot_close();
        GPL(GPS_A_BLEND);
    }
}

static inline void ppTexOne(const PpDraw* d) {
    const AnimPoseShapeDraw* draw = d->draw;
    animSetMaterial_Texture(draw->texCount, draw->texDataIds, wp->curPoseData->texData, wp->curPose->texAnimEntries,
                            wp->curPoseData->texBindCount, wp->curPoseData->texBinds,
                            &wp->textures[wp->files[wp->curPose->fileId].textureId]);
}

static inline void ppTevOne(const PpDraw* d) {
    mapSetMaterialTev(d->draw->texCount, d->draw->drawMode, wp->curPose->materialFlag, (f32(*)[4])s_ppu[d->unit].model);
}

static __attribute__((noinline)) void ppEmitTex(u32 lo, u32 hi) {
    if ((u32)wp->curPose->disableDraw != 0) {
        return;
    }
    PP_ITEM_LOOP(lo, hi) {
        if (s_ppi[k] & PP_UNIT) {
            continue;
        }
        gx_slot_open(PP_S(k, PPK_TEX));
        ppTexOne(&s_ppd[s_ppi[k]]);
        gx_slot_close();
        GPL(GPS_A_TEX);
    }
}

static __attribute__((noinline)) void ppEmitTev(u32 lo, u32 hi) {
    if ((u32)wp->curPose->disableDraw != 0) {
        return;
    }
    PP_ITEM_LOOP(lo, hi) {
        if (s_ppi[k] & PP_UNIT) {
            continue;
        }
        const PpDraw* d = &s_ppd[s_ppi[k]];
        g_modeling_mtx = (Mtx*)&s_ppu[d->unit].model;
        gx_slot_open(PP_S(k, PPK_TEV));
        ppTevOne(d);
        gx_slot_close();
        GPL(GPS_A_TEV);
    }
}

/* the paper block of renderProc, as written there */
static __attribute__((noinline)) void ppPaperOne(const PpDraw* d) {
    AnimationPoseData* cd;
    GXTexObj* texObj;
    BOOL texChange1, check1, texChange2, check2;
    const AnimPoseShapeDraw* draw = d->draw;
    AnimationPose* pose = wp->curPose;
    if ((u32)pose->typeFlags != 0) {
        GXTexObj* currTexObj;
        cd = wp->curPoseData;
        texChange1 = animSetMaterial_ChangeTexture(cd, draw, pose, wp->texObjs[0], wp->texDatas[0], *wp->paperMtxPtr[0], 1);
        check1 = texChange1;
        if (!texChange1) {
            cd = wp->curPoseData;
            pose = wp->curPose;
            texChange2 = animSetMaterial_ChangeTexture(cd, draw, pose, wp->texObjs[1], wp->texDatas[1], *wp->paperMtxPtr[1], 2);
            check1 = texChange2;
            check2 = texChange2;
        } else {
            check2 = FALSE;
        }
        if (check1 && (texChange1 && (s32)wp->paperTexMode0 == 0 || check2 && (s32)wp->paperTexMode1 == 0) && !draw->drawMode) {
            GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_RASA);
        }
        if (check1 && !draw->drawMode) {
            currTexObj = wp->curTexObj;
            if (currTexObj) {
                smartTexObj(currTexObj, wp->curTexData);
                if (wp->currDispMode != 3) {
                    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
                    GXSetBlendMode(GX_BM_NONE, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
                    GXSetZCompLoc(GX_FALSE);
                    GXSetAlphaCompare(GX_GEQUAL, 0x80u, GX_AOP_OR, GX_NEVER, 0);
                }
                texObj = wp->texObjs[texChange1 == 0];
                if (texObj) {
                    GXLoadTexObj(texObj, GX_TEXMAP0);
                    GXSetTexCoordGen2(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_TEXMTX0, GX_FALSE, GX_PTIDENTITY);
                    GXLoadTexMtxImm(*wp->paperMtxPtr[!texChange1], GX_TEXMTX0, GX_MTX2x4);
                }
                GXLoadTexObj(currTexObj, GX_TEXMAP1);
                GXSetTexCoordGen2(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX0, GX_TEXMTX1, GX_FALSE, GX_PTIDENTITY);
                GXLoadTexMtxImm(*wp->paperMtxPtr[2], GX_TEXMTX1, GX_MTX2x4);
                mapSetMaterialTev(2, 12, wp->curPose->materialFlag, (f32(*)[4])s_ppu[d->unit].model);
            }
        }
    }
    {
        AnimationPose* pose2 = wp->curPose;
        if (pose2->flags & ANIM_POSE_FLAG_TEX_OVERLAY) {
            texObj = wp->texObjs[0];
            if (texObj) {
                if (wp->paperMtxPtr[0]) {
                    cd = wp->curPoseData;
                    animSetMaterial_ChangeTexture(cd, draw, pose2, texObj, wp->texDatas[0], *wp->paperMtxPtr[0], 1);
                }
            }
        }
    }
}

/* a paper pose: texture, TEV and paper in draw order in one loop (their setters write the same texture words) */
static __attribute__((noinline)) void ppEmitMat(u32 lo, u32 hi) {
    const int mat = (u32)wp->curPose->disableDraw == 0;
    PP_ITEM_LOOP(lo, hi) {
        if (s_ppi[k] & PP_UNIT) {
            continue;
        }
        const PpDraw* d = &s_ppd[s_ppi[k]];
        g_modeling_mtx = (Mtx*)&s_ppu[d->unit].model;
        if (mat) {
            gx_slot_open(PP_S(k, PPK_TEX));
            ppTexOne(d);
            gx_slot_close();
            gx_slot_open(PP_S(k, PPK_TEV));
            ppTevOne(d);
            gx_slot_close();
        }
        gx_slot_open(PP_S(k, PPK_PAPER));
        ppPaperOne(d);
        gx_slot_close();
        GPL(GPS_A_PAPER);
    }
}

/* the vertex layout of one item, live (in the replay, before its draw: the draw changes the vertex description, so a
 * layout can only be decided after the draw before it) */
static __attribute__((noinline)) void ppLayoutOne(const PpDraw* d) {
    const PpUnit* u = &s_ppu[d->unit];
    const AnimPoseShapeDraw* draw = d->draw;
    const s32 tc2 = draw->texCount;
    const s8* texIds = (s8*)draw->texArrayIds;
    GXColor* clr0 = (GXColor*)((u8*)wp->curPoseData->clr0VtxBuffer + u->clr0Size);
    Vec *pos, *nrm;
    if ((s32)wp->useFloatScratch != 0) {
        pos = (Vec*)((u8*)wp->vtxArrayPos + u->posSize);
        nrm = (Vec*)((u8*)wp->vtxArrayNrm + u->nrmSize);
    } else {
        pos = (Vec*)((u8*)wp->curPose->vtxArrayPos + u->posSize);
        nrm = (Vec*)((u8*)wp->curPose->vtxArrayNrm + u->nrmSize);
    }
    u32 lkey[3 + 8];
    u32 ln = 0;
    lkey[ln++] = (u32)(uintptr_t)pos;
    lkey[ln++] = (u32)(uintptr_t)nrm;
    lkey[ln++] = (u32)(uintptr_t)clr0;
    if (tc2 >= 0 && tc2 <= 8) {
        for (int jj = 0; jj < tc2; jj++) {
            lkey[ln++] = (u32)(uintptr_t)u->texVtx[texIds[tc2 - jj - 1]];
        }
    }
    const int lm = (tc2 >= 0 && tc2 <= 8) ? gx_memo_enter(GXMEMO_LAYOUT, lkey, ln) : GXMEMO_OFF;
    if (lm != GXMEMO_SKIP) {
        GXClearVtxDesc();
        GXSetVtxDesc(GX_VA_POS, GX_INDEX16);
        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
        GXSetArray(GX_VA_POS, pos, sizeof(Vec));
        GXSetVtxDesc(GX_VA_NRM, GX_INDEX16);
        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
        GXSetArray(GX_VA_NRM, nrm, sizeof(Vec));
        GXSetVtxDesc(GX_VA_CLR0, GX_INDEX16);
        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
        GXSetArray(GX_VA_CLR0, clr0, sizeof(GXColor));
        for (int jj = 0; jj < tc2; jj++) {
            GXSetVtxDesc(GX_VA_TEX0 + jj, GX_INDEX16);
            GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0 + jj, GX_TEX_ST, GX_F32, 0);
            GXSetArray(GX_VA_TEX0 + jj, u->texVtx[texIds[tc2 - jj - 1]], sizeof(f32) * 2);
        }
        if (lm == GXMEMO_RUN) {
            gx_memo_leave(GXMEMO_LAYOUT, lkey, ln);
        }
    }
}

/* the draw of one item, live: nanimDraw, else the GXBegin fan loops (as renderProc) */
static __attribute__((noinline)) void ppDrawOne(const PpDraw* d) {
    const AnimPoseShapeDraw* draw = d->draw;
    AnimationPoseData* data = rpCurData();
    const s8* texIds = (s8*)draw->texArrayIds;
    const s32* firstId = draw->firstIdTex;
    const AnimDrawCallEntry* drawCall = &data->drawCalls[draw->firstDrawCall];
    const s32 tc2 = draw->texCount;
    const s32 drawCallCount = draw->drawCallCount;
    const s32 posFirstId = draw->firstIdPos;
    const s32 nrmFirstId = draw->firstIdNrm;
    const s32 clr0FirstId = draw->firstIdClr0;
    if (nanimDraw(data, draw)) {
        return;
    }
    if (tc2 == 1) {
        for (s32 j = 0; j < drawCallCount; j++, drawCall++) {
            const s32 firstDrawId = drawCall->first;
            data = wp->curPoseData;
            const u16 count = (u16)drawCall->count;
            const u16* posIndexPtr = (u16*)(data->posIndex + (firstDrawId + posFirstId)) + 1;
            const u16* nrmIndexPtr = (u16*)(data->nrmIndex + (firstDrawId + nrmFirstId)) + 1;
            const u16* clr0IndexPtr = (u16*)(data->clr0Index + (firstDrawId + clr0FirstId)) + 1;
            const u16* texIndexPtr = (u16*)(data->texIndex[texIds[0]] + (firstDrawId + firstId[texIds[0]])) + 1;
            GXBegin(GX_TRIANGLEFAN, GX_VTXFMT0, count);
            for (s32 k = count; k > 0; k--) {
                GXPosition1x16(ANIM_IDX16(posIndexPtr));
                posIndexPtr += 2;
                GXNormal1x16(ANIM_IDX16(nrmIndexPtr));
                nrmIndexPtr += 2;
                GXColor1x16(ANIM_IDX16(clr0IndexPtr));
                clr0IndexPtr += 2;
                GXTexCoord1x16(ANIM_IDX16(texIndexPtr));
                texIndexPtr += 2;
            }
        }
    } else {
        for (s32 jj = 0; jj < drawCallCount; jj++, drawCall++) {
            const s32 fd2 = drawCall->first;
            data = wp->curPoseData;
            const u16 cnt2 = (u16)drawCall->count;
            const u16* posIndexPtr = (u16*)(data->posIndex + (fd2 + posFirstId)) + 1;
            const u16* nrmIndexPtr = (u16*)(data->nrmIndex + (fd2 + nrmFirstId)) + 1;
            const u16* clr0IndexPtr = (u16*)(data->clr0Index + (fd2 + clr0FirstId)) + 1;
            GXBegin(GX_TRIANGLEFAN, GX_VTXFMT0, cnt2);
            for (s32 k2 = 0; k2 < cnt2; k2++, posIndexPtr += 2, nrmIndexPtr += 2, clr0IndexPtr += 2) {
                GXPosition1x16(ANIM_IDX16(posIndexPtr));
                GXNormal1x16(ANIM_IDX16(nrmIndexPtr));
                GXColor1x16(ANIM_IDX16(clr0IndexPtr));
                for (s32 l = tc2, index = 0; l > 0; l--, index++) {
                    const s32 texIndex = texIds[(u32)(tc2 - index - 1)];
                    GXTexCoord1x16((&wp->curPoseData->texIndex[texIndex][fd2 + firstId[texIndex]])[k2]);
                }
            }
        }
    }
}

/* one batch of items [lo, hi): the steps over the whole batch, then the replay in item order */
static void ppBatch(u32 lo, u32 hi, int paper) {
    gx_slot_begin();
    ppEmitMtx(lo, hi);
    ppEmitLB(lo, hi);
    if (paper) {
        ppEmitMat(lo, hi);
    } else {
        ppEmitTex(lo, hi);
        ppEmitTev(lo, hi);
    }
    if (gx_slot_failed()) {
        plat_fatal("posephase: GX slot arena overflow");
    }
    gx_slot_replay();
    for (u32 k = lo; k < hi; k++) {
        if (s_ppi[k] & PP_UNIT) {
            gx_slot_apply(PP_S(k, PPK_MTX));
            animZBiasShape();
            continue;
        }
        for (u32 kind = PPK_LIGHT; kind <= PPK_PAPER; kind++) {
            gx_slot_apply(PP_S(k, kind));
        }
            ppLayoutOne(&s_ppd[s_ppi[k]]);
        GPL(GPS_A_LAYOUT);
            if (s_pp_dry && s_ppv_nb < PP_MAXD + 1) { /* verify: a sample of the marked words before the draw, as PP_CHK takes in the original order */
            s_ppv_b[s_ppv_nb] = gx_slot_vsample(0, &s_ppv_bc[s_ppv_nb]);
            s_ppv_pbo[s_ppv_nb] = s_ppv_pbn;
            s_ppv_pbn += gx_slot_vlast(s_ppv_pb[s_ppv_pbn], PP_POOL - s_ppv_pbn > 256 ? 256 : PP_POOL - s_ppv_pbn);
            memcpy(s_ppv_bm[s_ppv_nb], s_ppu[s_ppd[s_ppi[k]].unit].model, sizeof(Mtx));
            s_ppv_nb++;
        }
        ppDrawOne(&s_ppd[s_ppi[k]]);
        GPL(GPS_A_DRAW);
        }
    gx_slot_end();
    s_ppst.batches++;
}

/* The pose's group tree in phase order. 1: drawn. 0: not taken, the caller runs dispProc. posephase=2 runs the dry
 * order here, puts the state back and returns 0 with the checks armed (ppVerifyEnd compares after dispProc). */
static int ppPose(s32 rootGroup) {
    if (s_pp < 0) {
        ppInit();
    }
    if (s_pp == 0) {
        return 0;
    }
    AnimationPose* pose = wp->curPose;
    const int paper = (u32)pose->typeFlags != 0;
    if (pose->dispCallback != NULL || (pose->flags & ANIM_POSE_FLAG_VIVIAN) || port_pc_on > 0 ||
        (!paper && (pose->flags & ANIM_POSE_FLAG_TEX_OVERLAY)) || !gx_slot_usable()) {
        s_ppst.fallback++;
        return 0;
    }
    const int gps_o = port_gp_on > 0 ? port_gp_sub_begin(1) : 0;
    s_ppnu = s_ppnd = s_ppni = 0;
    if (!ppWalk(-1, rootGroup)) {
        g_modeling_mtx_lv = 0;
        g_modeling_mtx = &g_modeling_mtx_stack[0];
        s_ppst.fallback++;
        if (gps_o) {
            port_gp_sub_end();
        }
        return 0;
    }
    GPL(GPS_A_NODE);
    if (s_pp == 2) {
        gx_slot_vsave();
        s_pp_dry = 1; /* samples before each draw; the draws are real (the vertex description is the draw's to change) */
        s_ppv_nb = 0;
        s_ppv_na = 0;
        s_ppv_pan = s_ppv_pbn = 0;
        for (u32 lo = 0; lo < s_ppni; lo += PP_B) {
            ppBatch(lo, lo + PP_B < s_ppni ? lo + PP_B : s_ppni, paper);
        }
        s_ppv_fb = gx_slot_vfull();
        s_pp_dry = 0;
        gx_slot_vrestore();
        if (s_zb_on) { /* the original order that follows starts from the unbiased projection */
            GXSetProjectionv(s_zb_p);
            s_zb_g = 0;
        }
    } else {
        for (u32 lo = 0; lo < s_ppni; lo += PP_B) {
            ppBatch(lo, lo + PP_B < s_ppni ? lo + PP_B : s_ppni, paper);
        }
        s_ppst.items += s_ppni;
    }
    g_modeling_mtx_lv = 0;
    g_modeling_mtx = &g_modeling_mtx_stack[0];
    s_ppst.poses++;
    if (s_pp == 1 && (s_ppst.poses & 511u) == 0) {
        u32 ms, ma, nb;
        gx_slot_stats(&ms, &ma, &nb);
        PLOG_I("posephase: %lu poses in phase order, %lu batches, %lu items, %lu poses not taken; largest slot %lu words, arena use %lu words",
               (unsigned long)s_ppst.poses, (unsigned long)s_ppst.batches, (unsigned long)s_ppst.items, (unsigned long)s_ppst.fallback,
               (unsigned long)ms, (unsigned long)ma);
    }
    if (gps_o) {
        port_gp_sub_end();
    }
    if (s_pp == 2) {
        s_pp_chk = 1; /* the original order follows (dispProc), with a sample before each draw */
        return 0;
    }
    return 1;
}

/* posephase=2, after dispProc: compare the samples of the two orders */
static void ppVerifyEnd(void) {
    if (!s_pp_chk) {
        return;
    }
    s_pp_chk = 0;
    s_ppv_pao[s_ppv_na] = s_ppv_pan;
    s_ppv_pbo[s_ppv_nb] = s_ppv_pbn;
    s_ppv_fa = gx_slot_vfull();
    s_ppst.checks++;
    const int n = s_ppv_na < s_ppv_nb ? (int)s_ppv_na : (int)s_ppv_nb;
    for (int i = 0; i < n; i++) {
        if (s_ppv_a[i] != s_ppv_b[i]) {
            if (s_ppst.mism < 24) {
                PLOG_W("posephase verify: pose %ld sample %d/%d words differ (A %08lx B %08lx)", (long)(wp->curPose - wp->poses), i,
                       n, (unsigned long)s_ppv_a[i], (unsigned long)s_ppv_b[i]);
                const u32 a0 = s_ppv_pao[i], a1 = s_ppv_pao[i + 1], b0 = s_ppv_pbo[i], b1 = i + 1 <= (int)s_ppv_nb ? s_ppv_pbo[i + 1] : s_ppv_pbn;
                PLOG_W("  A %lu words, B %lu words", (unsigned long)(a1 - a0), (unsigned long)(b1 - b0));
                PLOG_W("  pose flags %08lx type %lu items %lu units %lu draws %lu; model A %g %g %g %g | %g %g %g %g | %g %g %g %g",
                       (unsigned long)wp->curPose->flags, (unsigned long)wp->curPose->typeFlags, (unsigned long)s_ppni, (unsigned long)s_ppnu,
                       (unsigned long)s_ppnd, (double)s_ppv_am[i][0], (double)s_ppv_am[i][1], (double)s_ppv_am[i][2], (double)s_ppv_am[i][3],
                       (double)s_ppv_am[i][4], (double)s_ppv_am[i][5], (double)s_ppv_am[i][6], (double)s_ppv_am[i][7],
                       (double)s_ppv_am[i][8], (double)s_ppv_am[i][9], (double)s_ppv_am[i][10], (double)s_ppv_am[i][11]);
                PLOG_W("  model B %g %g %g %g | %g %g %g %g | %g %g %g %g", (double)s_ppv_bm[i][0], (double)s_ppv_bm[i][1],
                       (double)s_ppv_bm[i][2], (double)s_ppv_bm[i][3], (double)s_ppv_bm[i][4], (double)s_ppv_bm[i][5],
                       (double)s_ppv_bm[i][6], (double)s_ppv_bm[i][7], (double)s_ppv_bm[i][8], (double)s_ppv_bm[i][9],
                       (double)s_ppv_bm[i][10], (double)s_ppv_bm[i][11]);
                for (u32 q = 0, shown = 0; q < 256 && shown < 6 && (a0 + q < a1 || b0 + q < b1); q++) {
                    const int ha = a0 + q < a1, hb = b0 + q < b1;
                    if (ha && hb && s_ppv_pa[a0 + q][0] == s_ppv_pb[b0 + q][0] && s_ppv_pa[a0 + q][1] == s_ppv_pb[b0 + q][1]) {
                        continue;
                    }
                    shown++;
                    PLOG_W("  [%lu] A %s%lu=%08lx  B %s%lu=%08lx", (unsigned long)q, ha ? "w" : "-",
                           (unsigned long)(ha ? s_ppv_pa[a0 + q][0] : 0), (unsigned long)(ha ? s_ppv_pa[a0 + q][1] : 0),
                           hb ? "w" : "-", (unsigned long)(hb ? s_ppv_pb[b0 + q][0] : 0),
                           (unsigned long)(hb ? s_ppv_pb[b0 + q][1] : 0));
                }
            }
            s_ppst.mism++;
            break;
        }
    }
    for (int i = 0; i < n; i++) {
        if (s_ppv_ac[i] != s_ppv_bc[i]) {
            if (s_ppst.ctrmis < 8) {
                PLOG_W("posephase verify: pose %ld sample %d/%d dirty bits or counters differ (A %08lx B %08lx)",
                       (long)(wp->curPose - wp->poses), i, n, (unsigned long)s_ppv_ac[i], (unsigned long)s_ppv_bc[i]);
            }
            s_ppst.ctrmis++;
            break;
        }
    }
    if (s_ppv_na != s_ppv_nb) {
        if (s_ppst.mism < 24) {
            PLOG_W("posephase verify: pose %ld sample count A %lu B %lu", (long)(wp->curPose - wp->poses), (unsigned long)s_ppv_na,
                   (unsigned long)s_ppv_nb);
        }
        s_ppst.mism++;
    }
    if (s_ppv_fa != s_ppv_fb) {
        s_ppst.endmis++;
    }
    if ((s_ppst.checks & 255u) == 0) {
        u32 ms, ma, nb;
        gx_slot_stats(&ms, &ma, &nb);
        PLOG_I("posephase verify: %lu poses checked, %lu word mismatches, %lu counter mismatches, %lu end-state differences, %lu not taken; largest slot %lu words, arena %lu",
               (unsigned long)s_ppst.checks, (unsigned long)s_ppst.mism, (unsigned long)s_ppst.ctrmis, (unsigned long)s_ppst.endmis,
               (unsigned long)s_ppst.fallback, (unsigned long)ms, (unsigned long)ma);
    }
}
#endif

/** Draws pose poseId at x, y, z turned by rotY degrees and scaled, for draw stage xluMode. */
void animPoseDraw(s32 poseId, f32 x, f32 y, f32 z, f32 rotY, f32 scale, s32 xluMode) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    Mtx matrix;

    MTXTrans(matrix, x, y, z);
    animPoseDrawMtx(poseId, matrix, xluMode, rotY, scale);
}

// _animPoseDrawMtx
void animPoseMainSub(AnimationPose* pose);

/** Wraps an angle in degrees into 0..360. */
static inline f32 _animClampAngle(f32 a) {
    while (a < -360.0f)
        a += 360.0f;
    while (a >= 360.0f)
        a -= 360.0f;
    if (a < 0.0f)
        a += 360.0f;
    return a;
}

/** Wraps an angle in degrees into -360..360. */
static inline f32 _animClampAngle2(f32 a) {
    while (a < -360.0f)
        a += 360.0f;
    while (a >= 360.0f)
        a -= 360.0f;
    return a;
}

/** The 3D camera's yaw in degrees (0..360), from the direction it looks along. */
static inline f32 _animCamAngle(void) {
    CameraEntry* cam = camGetPtr(CAMERA_3D);
    return _animClampAngle(57.29579f * (f32)atan2(-(cam->cameraAt.x - cam->cameraPos.x), -(cam->cameraAt.z - cam->cameraPos.z)));
}

/**
 * Draws a pose with matrix for draw stage xluMode (skipped when the animation file has nothing for that stage,
 * or for a field pose in battle and a battle pose on the field):
 * applies the event colour and GX callback, turns a paper-turning pose smoothly to face the camera (from behind
 * when seen from the back), scales it, evaluates the animation if needed and draws its group tree.
 */
void _animPoseDrawMtx(AnimationPose* pose, Mtx matrix, s32 xluMode, f32 rotY, f32 scale) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE((s32)(pose - wp->poses));
    const u64 pc_t0 = PC_T();
    PC_N(PCN_POSEDRAW, 1);
#endif
    Mtx result;
    Mtx tmp2;
    Mtx tmp1;
    Mtx tmp3;
    GXColor col1;
    GXColor col2;
    AnimationPoseData* data;
    AnimData* anim;
    s32 keyframeIdx, nextKeyframeIdx;
    f32 keyframeBlend;
    f32 diff;
    s32 mode;

    data = animPoseGetBaseData(pose);
    keyframeIdx = pose->keyframeIdx;
    nextKeyframeIdx = pose->nextKeyframeIdx;
    keyframeBlend = pose->keyframeBlend;
    anim = data->anims[pose->animId].data;
    if (anim == NULL) {
        return;
    }
    if (wp->inBattle && pose->type == 0) {
        return;
    }
    if (!wp->inBattle && pose->type == 1) {
        return;
    }
    if (!(xluMode == 2 && (data->flags & 1)) && !(data->flags & (1 << xluMode))) {
        return;
    }
    mode = xluMode;
    col2 = pose->materialColor2;
    col1 = pose->materialColor;
    if (mapTestXLU(pose->materialFlag, &col1, &col2)) {
        mode = 3;
    }
    if (pose->gxCallback != NULL) {
        pose->gxCallback(mode);
    } else {
        switch (mode) {
            case 1:
                GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
                GXSetBlendMode(GX_BM_NONE, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
                GXSetZCompLoc(GX_TRUE);
                GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
                break;
            case 0:
            case 2:
                GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
                GXSetBlendMode(GX_BM_NONE, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
                GXSetZCompLoc(GX_FALSE);
                GXSetAlphaCompare(GX_GEQUAL, 0x80, GX_AOP_OR, GX_NEVER, 0);
                break;
            case 3:
                GXSetZMode(GX_TRUE, GX_LEQUAL, GX_FALSE);
                GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
                GXSetZCompLoc(GX_TRUE);
                GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
                break;
        }
        wp->currDispMode = mode;
    }
    if (pose->flags & ANIM_POSE_FLAG_PERA) {
        rotY += -90.0f;
        pose->peraRotY = rotY;
        diff = _animClampAngle2(_animCamAngle() - pose->peraRotY);
        if ((diff > 90.0f && diff <= 270.0f) || (diff < -90.0f && diff >= -270.0f)) {
            pose->peraTargetRotY = _animClampAngle2(180.0f + _animCamAngle());
        } else {
            pose->peraTargetRotY = _animCamAngle();
        }
        while (pose->peraTargetRotY - pose->rotationY > 180.0f) {
            pose->rotationY += 360.0f;
        }
        while (pose->peraTargetRotY - pose->rotationY < -180.0f) {
            pose->rotationY -= 360.0f;
        }
        if (pose->flags & ANIM_POSE_FLAG_INSTANT_TURN) {
            pose->rotationY = pose->peraTargetRotY;
        } else {
            pose->rotationY += 0.1f * (pose->peraTargetRotY - pose->rotationY);
        }
        rotY = pose->rotationY;
        if (rotY != 0.0f) {
            PSMTXRotRad(tmp2, 'y', 0.017453292f * rotY);
            PSMTXConcat(matrix, tmp2, result);
            matrix = result;
        }
        if (pose->scaleZFlip == -1.0f) {
            PSMTXScale(tmp2, 1.0f, 1.0f, -1.0f);
            PSMTXConcat(matrix, tmp2, result);
            matrix = result;
        }
    } else if (rotY) {
        PSMTXRotRad(tmp1, 'y', 0.017453292f * rotY);
        PSMTXConcat(matrix, tmp1, result);
        matrix = result;
    }
    if (scale != 1.0f) {
        PSMTXScale(tmp3, scale, scale, scale);
        PSMTXConcat(matrix, tmp3, result);
        matrix = result;
    }
    if (pose->lastFrameZero == -1) {
        animPoseMainSub(pose);
    }
    g_modeling_mtx_lv = 0;
    g_modeling_mtx = &g_modeling_mtx_stack[0];
    PSMTXCopy(matrix, *g_modeling_mtx);
    wp->curPose = pose;
    wp->curAnimData = anim;
    wp->curPoseData = data;
#ifdef TARGET_PORT
    const u64 pc_t1 = PC_T();
    if (!PC_ABL(PCA_FLUSH))
#endif
    {
        if ((s32)wp->useFloatScratch != 0) {
            DCFlushRange(wp->vtxArrayPos, animPoseGetBaseData(pose)->bufferPosNum * sizeof(Vec));
            DCFlushRange(wp->vtxArrayNrm, animPoseGetBaseData(pose)->bufferNrmNum * sizeof(Vec));
        } else {
            DCFlushRange(pose->vtxArrayPos, animPoseGetBaseData(pose)->bufferPosNum * sizeof(Vec));
            DCFlushRange(pose->vtxArrayNrm, animPoseGetBaseData(pose)->bufferNrmNum * sizeof(Vec));
        }
        GXInvalidateVtxCache();
    }
#ifdef TARGET_PORT
    PC_ADD(PC_FLUSH, pc_t1);
    PC_N(PCN_POSEDISP, 1);
    if (!PC_ABL(PCA_DISP)) {
        const u64 pc_t2 = PC_T();
        animZBiasBegin();
        if (!ppPose(data->groupCount - 1)) {
            dispProc(-1, data->groupCount - 1, keyframeIdx, nextKeyframeIdx, keyframeBlend);
            ppVerifyEnd();
        }
        animZBiasEnd();
        PC_ADD(PC_DISP, pc_t2);
    }
    PC_ADD(PC_POSE, pc_t0);
#else
    dispProc(-1, data->groupCount - 1, keyframeIdx, nextKeyframeIdx, keyframeBlend);
#endif
}

/** Stores the three paper texture matrices for the next draw (NULL for none). */
inline void animSetPaperMtx(Mtx m0, Mtx* m1, Mtx* m2) {
    if (m0 == NULL) {
        wp->paperMtxPtr[0] = NULL;
    } else {
        PSMTXCopy(m0, wp->paperMtx[0]);
        wp->paperMtxPtr[0] = &wp->paperMtx[0];
    }
    wp->paperMtxPtr[1] = m1;
    wp->paperMtxPtr[2] = m2;
}

// FAKE: the float-scratch block of animPoseDrawMtx as an inline helper (same code as animPoseMainSub); the sum becomes an inline local, numbered/coloured before posNum as in the target
static inline void apdScratchN(s32 posNum, s32 nrmNum) {
    s32 n = posNum + nrmNum;
    if (n <= wp->floatScratchRP) {
        if (wp->floatScratchWP + n > wp->floatScratchRP) {
            wp->floatScratchWP = 0;
        }
        wp->useFloatScratch = 1;
        wp->vtxArrayPos = &wp->floatScratch[wp->floatScratchWP];
        wp->floatScratchWP += posNum;
        wp->vtxArrayNrm = &wp->floatScratch[wp->floatScratchWP];
        wp->floatScratchWP += nrmNum;
    }
}
// FAKE: the C0 block of animPoseDrawMtx written as an inline helper; its locals become inline temps, which gives the target nonvolatile colours (m/data) and stack slots
static inline void apdEval(AnimationPose* pose, Mtx matrix, f32 rotY, f32 scale) {
    Mtx tmp;
    Mtx* m;
    Mtx rot;
    Mtx scl;
    AnimationPoseData* data;
    data = *((AnimationPoseData**)wp->files[pose->fileId].handle->data);
    m = (Mtx*)matrix;
    if ((!(pose->flags & ANIM_POSE_FLAG_PERA)) && rotY) {
        PSMTXRotRad(rot, 'y', 0.017453292f * rotY);
        PSMTXConcat(matrix, rot, tmp);
        m = &tmp;
    }
    if (1.0f != scale) {
        PSMTXScale(scl, scale, scale, scale);
        PSMTXConcat(*m, scl, tmp);
        m = &tmp;
    }
    g_modeling_mtx_lv = 0;
    g_modeling_mtx = &g_modeling_mtx_stack[0];
    PSMTXCopy(*m, *g_modeling_mtx);
    wp->curPose = pose;
    wp->curPoseData = data;
    evalProc(-1, data->groupCount - 1);
}
#pragma push
// FAKE: turns off lifetime splitting so the register allocation matches the target; removing it changes the code
#pragma opt_lifetimes off
/**
 * Draws pose poseId with matrix for draw stage xluMode, rotY and scale.
 * A pose with a paper overlay is drawn as that overlay,
 * textured with the pose's own image rendered offscreen and stretched to the overlay's shape.
 */
void animPoseDrawMtx(s32 poseId, Mtx matrix, s32 xluMode, f32 rotY, f32 scale) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    Mtx m1;
    static Mtx mtx;
    Mtx m2;
    const char* name;
    AnimationPose* paper;
    AnimationPose* pose;
    s32 scratchNum[2];
    AnimationPoseData* pd;
    pose = &wp->poses[poseId];
    if (pose->paperId != (-1)) {
        if (pose->flags & (ANIM_POSE_FLAG_WORLD_POSITIONS | ANIM_POSE_FLAG_WORLD_MATRICES)) {
            apdEval(pose, matrix, rotY, scale);
        }
        paper = &wp->poses[pose->paperId];
        // FAKE: (animPoseGetBaseData) bypasses the macro so the real inline is used; its return temp keeps the paper wp load out of the early simplify pushes (wp r3 / files r4 / poses r5)
        pd = (animPoseGetBaseData)(paper);
        if (((xluMode != 2) || (!(pd->flags & 1))) && (!(pd->flags & (1 << xluMode)))) {
            return;
        }
        if (paper->typeFlags & ANIM_POSE_TYPE_SHARED_PAPER) {
            scratchNum[1] = pd->bufferPosNum;
            scratchNum[0] = pd->bufferNrmNum;
            apdScratchN(scratchNum[1], scratchNum[0]);
            name = ANIM_INDEX_NAME(pose->paperAnimIdx);
            if (ANIM_NAME_INDEX(name) != -1) {
                // FAKE: the inlined animPoseSetAnim (its animName param re-reads the paper anim id) adds the coalesced param copy the target has (p2 r29 / xluMode r28)
                animPoseSetAnim(pose->paperId, ANIM_INDEX_NAME(animPosePaperAnimId(pose)), FALSE);
            }
            paper->localTime = animTimeGetTime(paper->type);
            paper->lastFrameZero = -1;
            paper->lastFrameTime = 0.0f;
            paper->curKeyValue = 0;
            paper->loopTime = 0.0f;
            paper->localTime = pose->localTimeInit;
            animPoseMain(pose->paperId);
        }
        {
            struct smartEntry* t0 = pose->paperCapture0;
            struct smartEntry* t1 = pose->paperCapture1;
            wp->texObjs[0] = (t0) ? &pose->paperTexObj[0] : (NULL);
            wp->texObjs[1] = (t1) ? &pose->paperTexObj[1] : (NULL);
            wp->curTexObj = NULL;
            wp->texDatas[0] = t0;
            wp->texDatas[1] = t1;
            wp->curTexData = NULL;
            wp->paperTexMode0 = 1;
            wp->paperTexMode1 = 1;
        }
        paper->materialFlag = pose->materialFlag;
        paper->materialLightFlag = pose->materialLightFlag;
        paper->materialColor = pose->materialColor;
        paper->materialColor2 = pose->materialColor2;
        if (pose->flags & ANIM_POSE_FLAG_PAPER_RECT_CACHE) {
            PSMTXScale(m1, pose->paperTexScaleX, pose->paperTexScaleY, 1.0f);
            PSMTXTrans(m2, *((f32*)(0x104 + ((u8*)pose))), pose->paperTexOfsY, 0.0f);
            PSMTXConcat(m1, m2, m1);
            animSetPaperMtx(m1, NULL, NULL);
            PSMTXScale(m1, pose->paperScaleXZ, pose->paperScaleY, pose->paperScaleXZ);
            if (wp->inBattle) {
                PSMTXTrans(m2, 0.0f, 2.0f * pose->paperOfsY, 0.0f);
            } else {
                PSMTXTrans(m2, 0.0f, pose->paperOfsY, 0.0f);
            }
            PSMTXConcat(m2, m1, m1);
            PSMTXConcat(matrix, m1, mtx);
            matrix = mtx;
        } else {
            PSMTXScale(m1, pose->paperTexScaleX, pose->paperTexScaleY, 1.0f);
            PSMTXTrans(m2, pose->paperTexOfsX, pose->paperTexOfsY, 0.0f);
            PSMTXConcat(m1, m2, m1);
            PSMTXTrans(m2, 0.5f, 1.0f, 0.0f);
            PSMTXConcat(m1, m2, m1);
            PSMTXScale(m2, 1.0f / pose->paperScaleXZ, 1.0f / pose->paperScaleY, 1.0f);
            PSMTXConcat(m1, m2, m1);
            PSMTXTrans(m2, -0.5f, -1.0f, 0.0f);
            PSMTXConcat(m1, m2, m1);
            animSetPaperMtx(m1, NULL, NULL);
        }
    } else {
        pd = *((AnimationPoseData**)wp->files[pose->fileId].handle->data);
        if (((xluMode != 2) || (!(pd->flags & 1))) && (!(pd->flags & (1 << xluMode)))) {
            return;
        }
    }
    if (pose->paperId != (-1)) {
        _animPoseDrawMtx(paper, matrix, xluMode, rotY, scale);
        wp->paperMtxPtr[0] = NULL;
        wp->paperMtxPtr[1] = NULL;
        wp->paperMtxPtr[2] = NULL;
        if (paper->typeFlags & ANIM_POSE_TYPE_SHARED_PAPER) {
            wp->useFloatScratch = 0;
        }
    } else {
        _animPoseDrawMtx(pose, matrix, xluMode, rotY, scale);
    }
}
#pragma pop

u32 anim_ext_tex_size;

/** Sets the textures (and their data) the next paper overlay draw substitutes, and the paper texture mode. */
void animSetPaperTexObj(GXTexObj* obj1, GXTexObj* obj2, GXTexObj* obj3, void* data1, void* data2, void* data3, s32 paperTexMode, s32 unused) {
    wp->texObjs[0] = data1 ? obj1 : NULL;
    wp->texObjs[1] = data2 ? obj2 : NULL;
    wp->curTexObj = data3 ? obj3 : NULL;
    wp->texDatas[0] = data1;
    wp->texDatas[1] = data2;
    wp->curTexData = data3;
    wp->paperTexMode0 = paperTexMode;
    wp->paperTexMode1 = paperTexMode;
}

/**
 * Drops a reference to animation file fileId; the last user frees it
 * and its texture file (when nobody else uses that).
 */
inline void animPoseFileRelease(s32 fileId) {
    AnimationPoseFile* file = &wp->files[fileId];
    AnimationTextureFile* tex;

    file->references--;
    if (file->references <= 0) {
        file->active = 0;
#ifdef TARGET_PORT
        nanimRelease(fileId);
#endif
        tex = &wp->textures[file->textureId];
        tex->references--;
        if (tex->references <= 0) {
            fileFree(tex->handle);
            tex->active = FALSE;
        }
        fileFree(file->handle);
    }
}

/**
 * Releases pose poseId: paper overlays drop a reference;
 * normal poses free their world position and matrix buffers and their animation file.
 */
void animPoseRelease(s32 poseId) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    AnimationPose* pose = &wp->poses[poseId];

    if ((u32)pose->typeFlags != 0) {
        animPaperPoseRelease(poseId);
    } else {
        if (pose->flags & ANIM_POSE_FLAG_WORLD_POSITIONS) {
            smartFree((smartEntry*)pose->worldPositions);
        }
        if (pose->flags & ANIM_POSE_FLAG_WORLD_MATRICES) {
            smartFree((smartEntry*)pose->worldMatrices);
        }
        animPoseFileRelease(pose->fileId);
        pose->flags = 0;
    }
}

/** Drops a reference to the paper pose poseId and releases it with its file when no user is left. */
void animPaperPoseRelease(s32 poseId) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    AnimationPose* pose = &wp->poses[poseId];

    pose->references--;
    if (pose->references < 0) {
        animPoseFileRelease(pose->fileId);
        pose->flags = 0;
    }
}

/**
 * Releases every pose of type type (0 field, 1 battle, 2 shared), e.g. when leaving a map or a battle;
 * releasing the battle poses also leaves battle mode. Then reallocates the vertex buffers of the rest.
 */
void animPoseAutoRelease(s32 type) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE_ALL();
#endif
    int i;
    AnimationPose* pose;

    for (i = 0; i < wp->totalPoses; i++) {
        pose = animPoseGetAnimPosePtr(i);
        if (pose->flags & ANIM_POSE_FLAG_USED && pose->type == type) {
            animPoseRelease(i);
        }
    }
    if (type == 1) {
        wp->inBattle = FALSE;
    }
    animPoseRefresh();
}

/** Offscreen draw callback: renders every pose that has a paper overlay into its own texture. */
static void animPaperPoseDisp(CameraId camId, void* param) {
    int i;
    AnimationPose* pose;

    for (i = 0, pose = wp->poses; i < wp->totalPoses; i++, pose++) {
        if (pose->flags & ANIM_POSE_FLAG_USED && pose->paperId != -1) {
            animPaperPoseDispSub(0, pose);
        }
    }
}

#include "sdk/DEMOInit.h"
void _animPoseDrawMtx(AnimationPose* pose, Mtx matrix, s32 xluMode, f32 rotY, f32 scale);
/**
 * Renders one pose with a paper overlay offscreen (unturned) into a texture sized to its screen bounding box,
 * so the overlay can be drawn with the character's image;
 * with rectangle caching on, the rectangle is only remeasured when it changes.
 */
static void animPaperPoseDispSub(s32 unused, AnimationPose* arg) {
    AnimationPose* pose;
    AnimData* d;
    Mtx m, save;
    GXColor col1;
    u16 h;
    GXColor col2;
    s32 lightFlag;
    u32 flags;
    s32 matFlag;
    u16 left, top, right, bottom;
    f32 scale, hh;
    s32 t, b, e, a, x1, y0, y1;
    u16 w;

    pose = arg;
    scale = 8.0f;
    if (!(arg->flags & ANIM_POSE_FLAG_USED)) {
        return;
    }
    // FAKE: dead int-guarded re-definition (COLOURING M). The second reaching def stops IRO pass-0 copy
    // propagation, so 'pose' stays a named local (numbered above d) instead of the low parameter vreg;
    // the arm is folded away (t is reassigned before its next use). Behaviour-identical.
    t = 0;
    if (t != 0) {
        pose = arg;
    }
    d = animPoseGetBaseData(pose)->anims[pose->animId].data;
    scale *= 25.74f / (d->bboxMax.y - d->bboxMin.y);
    hh = 0.75f * DEMOGetRenderModeObj()->efbHeight;
    sysWaitDrawSync();
    GXClearBoundingBox();
    MTXTrans(m, 0.0f, 0.25f * -(f32)DEMOGetRenderModeObj()->efbHeight - d->bboxMin.y * scale, 0.0f);
    flags = pose->flags;
    matFlag = pose->materialFlag;
    lightFlag = pose->materialLightFlag;
    col1 = pose->materialColor;
    col2 = pose->materialColor2;
    pose->flags = flags & ~ANIM_POSE_FLAG_PERA;
    pose->materialColor = (GXColor){0xFF, 0xFF, 0xFF, 0xFF};
    pose->materialColor2 = (GXColor){0xFF, 0xFF, 0xFF, 0xFF};
    pose->materialLightFlag = 0;
    if (pose->vivianType) {
        PSMTXCopy(pose->matrix, save);
        PSMTXCopy(m, pose->matrix);
    }
    _animPoseDrawMtx(pose, m, 2, 0.0f, scale);
    pose->flags = flags;
    pose->materialFlag = matFlag;
    pose->materialColor = col1;
    pose->materialColor2 = col2;
    pose->materialLightFlag = lightFlag;
    if (pose->vivianType) {
        PSMTXCopy(save, pose->matrix);
    }
    sysWaitDrawSync();
    GXReadBoundingBox(&left, &top, &right, &bottom);
    if (left > right) {
        left = 0;
        top = 0;
        right = 16;
        bottom = 16;
    }
    if (pose->flags & ANIM_POSE_FLAG_PAPER_RECT_CACHE && pose->flags & ANIM_POSE_FLAG_PAPER_RECT_DIRTY &&
        gp->inBattle) {
        a = d->bboxMin.x * scale + (s32)(DEMOGetRenderModeObj()->fbWidth / 2);
        x1 = d->bboxMax.x * scale + (s32)(DEMOGetRenderModeObj()->fbWidth / 2);
        y0 = hh - scale * (d->bboxMax.y - d->bboxMin.y);
        y1 = hh;
        if (a <= left && x1 >= right && y0 <= top && y1 >= bottom) {
            left = a;
            right = x1;
            top = y0;
            bottom = y1;
        }
    }
    if (left < 2) {
        left = 2;
    }
    if (top < 2) {
        top = 2;
    }
    if (right > DEMOGetRenderModeObj()->fbWidth - 2) {
        right = DEMOGetRenderModeObj()->fbWidth - 2;
    }
    if (bottom > DEMOGetRenderModeObj()->efbHeight - 2) {
        bottom = DEMOGetRenderModeObj()->efbHeight - 2;
    }
    if (pose->flags & ANIM_POSE_FLAG_PAPER_RECT_CACHE) {
        if (pose->flags & ANIM_POSE_FLAG_PAPER_RECT_DIRTY) {
            a = DEMOGetRenderModeObj()->fbWidth / 2 - left;
            t = right - DEMOGetRenderModeObj()->fbWidth / 2;
            b = a;
            if (a < t) {
                b = t;
            }
            a = 0.5f * b;
            e = 0.14881f * (bottom - top);
            pose->paperRectLeft = DEMOGetRenderModeObj()->fbWidth / 2 - b - a;
            pose->paperRectRight = DEMOGetRenderModeObj()->fbWidth / 2 + b + a;
            pose->paperRectTop = top - e;
            pose->paperRectBottom = bottom + e;
            pose->paperScaleXZ = (8.0f / scale) * ((f32)(pose->paperRectRight - pose->paperRectLeft) / 150.0f);
            pose->paperScaleY = (8.0f / scale) * ((f32)(pose->paperRectBottom - pose->paperRectTop) / 215.0f);
            pose->paperOfsY = d->bboxMin.y + (hh - bottom) / scale;
            pose->flags &= ~ANIM_POSE_FLAG_PAPER_RECT_DIRTY;
        }
    } else {
        s32 padX; // first the left half-width, then the horizontal padding
        s32 padY;
        padX = DEMOGetRenderModeObj()->fbWidth / 2 - left;
        t = right - DEMOGetRenderModeObj()->fbWidth / 2;
        b = padX;
        if (padX < t) {
            b = t;
        }
        padX = 0.5f * b;
        padY = 0.14881f * (bottom - top);
        pose->paperRectLeft = DEMOGetRenderModeObj()->fbWidth / 2 - b - padX;
        pose->paperRectRight = DEMOGetRenderModeObj()->fbWidth / 2 + b + padX;
        pose->paperRectTop = top - padY;
        pose->paperRectBottom = bottom + padY;
        pose->paperScaleXZ = (8.0f / scale) * ((f32)(pose->paperRectRight - pose->paperRectLeft) / 150.0f);
        pose->paperScaleY = (8.0f / scale) * ((f32)(pose->paperRectBottom - pose->paperRectTop) / 215.0f);
        pose->paperOfsY = d->bboxMin.y + (hh - bottom) / scale;
    }
    left -= 2;
    top -= 2;
    right += 2;
    bottom += 2;
    left -= left & 1;
    top -= top & 1;
    right += right & 1;
    bottom += bottom & 1;
    w = right - left;
    h = bottom - top;
    pose->paperTexOfsX = -((f32)left - pose->paperRectLeft) / (f32)(pose->paperRectRight - pose->paperRectLeft);
    pose->paperTexOfsY = -((f32)top - pose->paperRectTop) / (f32)(pose->paperRectBottom - pose->paperRectTop);
    pose->paperTexScaleX = (f32)(pose->paperRectRight - pose->paperRectLeft) / (f32)w;
    pose->paperTexScaleY = (f32)(pose->paperRectBottom - pose->paperRectTop) / (f32)h;
    GXSetTexCopySrc(left, top, w, h);
    GXSetTexCopyDst(w, h, GX_TF_RGB5A3, GX_FALSE);
    pose->paperCapture0 = smartAlloc(GXGetTexBufferSize(w, h, GX_TF_RGB5A3, GX_FALSE, 0), 3);
    GXCopyTex(pose->paperCapture0->address, GX_TRUE);
    GXPixModeSync();
    GXInitTexObj(&pose->paperTexObj[0], pose->paperCapture0->address, w, h, GX_TF_RGB5A3, GX_CLAMP, GX_CLAMP, GX_FALSE);
    pose->paperCapture1 = 0;
}

void _animPoseDrawMtx(AnimationPose* pose, Mtx matrix, s32 xluMode, f32 rotY, f32 scale);
#include "sdk/DEMOInit.h"
// target .bss/.sbss pad (uninitialised objects are emitted in reverse order, so this sits last)

/** Returns the id of the first used pose of type type loaded from animation file name, or -1. */
inline s32 animPoseSearchName(const char* name, s32 type) {
    AnimationPose* pose;
    s32 i;

    for (i = 0; i < wp->totalPoses; i++) {
        pose = &wp->poses[i];
        if (pose->flags & ANIM_POSE_FLAG_USED && pose->type == type &&
            !strcmp(animPoseGetBaseData(pose)->fileName, name)) {
            break;
        }
    }
    if (i == wp->totalPoses) {
        i = -1;
    }
    return i;
}

#pragma push
// FAKE: turns off lifetime splitting so the register allocation matches the target; removing it changes the code
#pragma opt_lifetimes off
/**
 * Renders frame frame of animation anim of the loaded pose group at scale into the EFB (white material, no paper
 * effect), copies its bounding box to a new RGB5A3 texture (*image, obj)
 * and returns the box relative to the screen centre in x0..y1; the pose is restored afterwards.
 * Used by extdrv for its crowds of flat sprites.
 * The clamp of the bottom edge tests top instead of bottom, as in the original.
 */
void animPoseDisp_MakeExtTexture(const char* group, const char* anim, f32 frame, f32 scale, GXTexObj* obj,
                                 void** image, s32* x0, s32* y0, s32* x1, s32* y1) {
    AnimationPose* pose;
    AnimationPose backup;
    Mtx m;
    GXColor col1, col2;
    u32 flags;
    s32 matFlag;
    u16 left, top, right, bottom;
    u16 w, h;
    f32 hw, hh;
    s32 i;

    i = animPoseSearchName(group, gp->inBattle != 0);
    if (i < 0) {
        return;
    }
    pose = &wp->poses[i];
    backup = *pose;
    pose->paperId = -1;
    animPoseSetAnim(i, anim, FALSE);
    pose->localTime = animTimeGetTime(pose->type);
    pose->lastFrameZero = -1;
    pose->lastFrameTime = 0.0f;
    pose->curKeyValue = 0;
    pose->loopTime = 0.0f;
    animPoseSetLocalTime(i, frame);
    animPoseMain(i);

    hw = 0.5f * DEMOGetRenderModeObj()->fbWidth;
    hh = 0.75f * DEMOGetRenderModeObj()->efbHeight;
    sysWaitDrawSync();
    GXClearBoundingBox();
    MTXTrans(m, 0.0f, 0.25f * -(f32)DEMOGetRenderModeObj()->efbHeight, 0.0f);
    flags = pose->flags;
    matFlag = pose->materialFlag;
    col1 = pose->materialColor;
    col2 = pose->materialColor2;
    pose->flags = flags & ~ANIM_POSE_FLAG_PERA;
    pose->materialFlag = 0;
    pose->materialColor = (GXColor){0xFF, 0xFF, 0xFF, 0xFF};
    pose->materialColor2 = (GXColor){0xFF, 0xFF, 0xFF, 0xFF};
    _animPoseDrawMtx(pose, m, 1, 0.0f, scale);
    _animPoseDrawMtx(pose, m, 2, 0.0f, scale);
    _animPoseDrawMtx(pose, m, 3, 0.0f, scale);
    pose->materialColor = col1;
    pose->materialColor2 = col2;
    pose->flags = flags;
    pose->materialFlag = matFlag;
    sysWaitDrawSync();
    GXReadBoundingBox(&left, &top, &right, &bottom);
    if (left > right) {
        top = left = 0;
        bottom = right = 16;
    }
    if (left < 2) {
        left = 2;
    }
    if (top < 2) {
        top = 2;
    }
    if (right > DEMOGetRenderModeObj()->fbWidth - 2) {
        right = DEMOGetRenderModeObj()->fbWidth - 2;
    }
    if (top > DEMOGetRenderModeObj()->efbHeight - 2) {
        top = DEMOGetRenderModeObj()->efbHeight - 2;
    }
    left -= left & 1;
    top -= top & 1;
    right += right & 1;
    bottom += bottom & 1;
    w = right - left;
    h = bottom - top;
    GXSetTexCopySrc(left, top, w, h);
    GXSetTexCopyDst(w, h, GX_TF_RGB5A3, GX_FALSE);
    anim_ext_tex_size += GXGetTexBufferSize(w, h, GX_TF_RGB5A3, GX_FALSE, 0);
    *image = smartAlloc(GXGetTexBufferSize(w, h, GX_TF_RGB5A3, GX_FALSE, 0), 1);
    GXCopyTex(((smartEntry*)*image)->address, GX_TRUE);
    GXPixModeSync();
    GXInitTexObj(obj, ((smartEntry*)*image)->address, w, h, GX_TF_RGB5A3, GX_CLAMP, GX_CLAMP, GX_FALSE);
    *x0 = left - (s32)hw;
    *y0 = top - (s32)hh;
    *x1 = right - (s32)hw;
    *y1 = bottom - (s32)hh;
    *pose = backup;
}
#pragma pop

/** Copies the three paper texture matrices for the next draw (NULL for none). */
void animSetPaperTexMtx(Mtx mtx1, Mtx mtx2, Mtx mtx3) {
    if (mtx1 == NULL) {
        wp->paperMtxPtr[0] = NULL;
    } else {
        PSMTXCopy(mtx1, wp->paperMtx[0]);
        wp->paperMtxPtr[0] = &wp->paperMtx[0];
    }
    if (mtx2 == NULL) {
        wp->paperMtxPtr[1] = NULL;
    } else {
        PSMTXCopy(mtx2, wp->paperMtx[1]);
        wp->paperMtxPtr[1] = &wp->paperMtx[1];
    }
    if (mtx3 == NULL) {
        wp->paperMtxPtr[2] = NULL;
    } else {
        PSMTXCopy(mtx3, wp->paperMtx[2]);
        wp->paperMtxPtr[2] = &wp->paperMtx[2];
    }
}

/**
 * Starts loading animation file name and its textures in group's archive in the background,
 * with callback for the model; TRUE once both are loaded (or missing), FALSE while still loading.
 */
BOOL animGroupBaseAsync(const char* name, s32 group, void* callback) {
    FileEntry* model;
    FileEntry* anim;

    switch (group) {
        case 0:
            fileSetCurrentArchiveType(1);
            break;
        case 1:
            fileSetCurrentArchiveType(2);
            break;
        case 2:
            fileSetCurrentArchiveType(0);
            break;
    }
    model = fileAsyncf(5, callback, "%s/%s", "a", name);
    anim = fileAsyncf(4, NULL, "%s/%s-", "a", animGetTexName(name));
    if (fileAsyncMissing(model)) {
        return TRUE;
    }
    if (model == NULL) {
        return FALSE;
    }
    if (fileAsyncMissing(anim)) {
        return TRUE;
    }
    return anim != NULL;
}

/** Returns the texture file name the animation file name uses, from a/ag2tg.bin; "" if it is not listed. */
const char* animGetTexName(const char* name) {
    void** data = wp->mp_ag2tg->data;
    s32 size;
    s32 i;
    char* entry;

    size = ((smartEntry*)data)->size; // file data handle: address, then size
    entry = data[0];

    for (i = 0; i < size; entry += 0x20, i += 0x20) {
        if (!strcmp(entry, name)) {
            return entry + 0x20;
        }
    }
    return "";
}

// FAKE: stand-in for a function the linker stripped; codegen runs bottom-up, so its 0.0f, the
// degrees-to-radians factor and the int-to-float conversion constant land in the pool in the target
// order. It is dead-stripped at link and emits nothing in the DOL.
void animStrippedPool(f32* p, u32 n) {
    p[0] = 0.0f;
    p[1] = 0.017453292f * p[1];
    p[2] = n;
}

/** Returns pose poseId's entry. */
#ifdef TARGET_PORT
/* address of pose poseId without the early-job settle of animPoseGetAnimPosePtr: for prefetch only, never dereferenced */
const void* port_anim_pose_addr(s32 poseId) {
    return &wp->poses[poseId];
}
#endif

AnimationPose* animPoseGetAnimPosePtr(s32 poseId) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    return &wp->poses[poseId];
}

/** Returns the data of pose poseId's current animation. */
AnimData* animPoseGetAnimDataPtr(s32 poseId) {
    AnimationPose* pose = animPoseGetAnimPosePtr(poseId);
    return animPoseGetAnimBaseDataPtr(poseId)->anims[pose->animId].data;
}

/** Returns the animation file data pose poseId was loaded from. */
AnimationPoseData* animPoseGetAnimBaseDataPtr(s32 poseId) {
    AnimationPose* pose = animPoseGetAnimPosePtr(poseId);
    return *wp->files[pose->fileId].handle->data;
}

/** Returns the table entry (name and data) of pose poseId's current animation. */
AnimTableEntry* animPoseGetCurrentAnim(s32 poseId) {
    AnimationPoseData* data = animPoseGetAnimBaseDataPtr(poseId);
    return &data->anims[animPoseGetAnimPosePtr(poseId)->animId];
}

/** Tells whether pose poseId's animation file has translucent parts (file flag 8). */
BOOL animPoseTestXLU(s32 poseId) {
    return (animPoseGetAnimBaseDataPtr(poseId)->flags >> 3) & 1;
}

/**
 * Walks the pose's group tree from groupId and pushes each visible group's node matrix,
 * storing the groups' world positions or matrices when the pose asked for them; it does not draw.
 */
static void evalProc(s32 parentId, s32 groupId) {
    AnimPoseGroup* group;
    AnimPoseGroup* parent;
    AnimPoseNode* node;
    AnimationPose* pose;
    AnimationPoseData* data;
    f32 sx, sy, sz;

    if (groupId == -1) {
        return;
    }
    pose = wp->curPose;
    data = wp->curPoseData;
    group = &data->groups[groupId];
    if (pose->groupVisibility[group->visibilityId]) {
        pose = wp->curPose;
        node = (AnimPoseNode*)((u32*)pose->nodes + group->nodeId);
        if (group->useSSC) {
            if (parentId == -1) {
                sx = sy = sz = 1.0f;
            } else {
                parent = &data->groups[parentId];
                if (!parent->useSSC) {
                    sx = sy = sz = 1.0f;
                } else {
                    AnimPoseNode* pnode = (AnimPoseNode*)((u32*)pose->nodes + parent->nodeId);
                    sx = pnode->scale.x;
                    sy = pnode->scale.y;
                    sz = pnode->scale.z;
                }
            }
            pushGXModelMtx_JointNode__(node, sx, sy, sz);
        } else {
            pushGXModelMtx_TransformNode__(node);
        }
        if (wp->curPose->flags & ANIM_POSE_FLAG_WORLD_POSITIONS) {
            Vec pos = {0.0f, 0.0f, 0.0f};
            pos.x = (*g_modeling_mtx)[0][3];
            pos.y = (*g_modeling_mtx)[1][3];
            pos.z = (*g_modeling_mtx)[2][3];
            (*wp->curPose->worldPositions)[groupId] = pos;
        }
        if (wp->curPose->flags & ANIM_POSE_FLAG_WORLD_MATRICES) {
            PSMTXCopy(*g_modeling_mtx, (*wp->curPose->worldMatrices)[groupId]);
        }
        if (!(wp->curPose->flags & ANIM_POSE_FLAG_VIVIAN) || groupId != wp->curPose->vivianGroupNo[0]) {
            evalProc(groupId, group->childGroupId);
        }
        g_modeling_mtx_lv--;
        g_modeling_mtx = &g_modeling_mtx_stack[g_modeling_mtx_lv];
    }
    evalProc(groupId, group->brotherGroupId);
}

/**
 * Makes pose poseId record the world position of each of its groups
 * when evaluated (for attaching things to body parts), allocating the buffer from the pose's heap.
 */
void animPoseWorldPositionEvalOn(s32 poseId) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    AnimationPose* pose = &wp->poses[poseId];
    AnimationPoseData* data = animPoseGetBaseData(pose);
    u8 heap;

    if (!(pose->flags & ANIM_POSE_FLAG_WORLD_POSITIONS)) {
        pose->flags |= ANIM_POSE_FLAG_WORLD_POSITIONS;
        switch (pose->type) {
            case 0:
                heap = 1;
                break;
            case 1:
                heap = 2;
                break;
            case 2:
                heap = 0;
                break;
        }
        pose->numWorldPositions = data->groupCount;
        pose->worldPositions = (Vec**)smartAlloc(sizeof(Vec) * data->groupCount, heap);
    }
}

/** Stops pose poseId recording group world positions and frees the buffer. */
void L_animPoseWorldPositionEvalOff(s32 poseId) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    AnimationPose* pose = &wp->poses[poseId];

    if (pose->flags & ANIM_POSE_FLAG_WORLD_POSITIONS) {
        pose->flags &= ~ANIM_POSE_FLAG_WORLD_POSITIONS;
        smartFree((smartEntry*)pose->worldPositions);
        pose->worldPositions = NULL;
    }
}

/**
 * Makes pose poseId record the world matrix of each of its groups when evaluated,
 * allocating the buffer from the pose's heap.
 */
void animPoseWorldMatrixEvalOn(s32 poseId) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    AnimationPose* pose = &wp->poses[poseId];
    AnimationPoseData* data = animPoseGetBaseData(pose);
    u8 heap;

    if (!(pose->flags & ANIM_POSE_FLAG_WORLD_MATRICES)) {
        pose->flags |= ANIM_POSE_FLAG_WORLD_MATRICES;
        switch (pose->type) {
            case 0:
                heap = 1;
                break;
            case 1:
                heap = 2;
                break;
            case 2:
                heap = 0;
                break;
        }
        pose->numWorldMatrices = data->groupCount;
        pose->worldMatrices = (Mtx**)smartAlloc(sizeof(Mtx) * data->groupCount, heap);
    }
}

/** Updates Vivian's (or Marilyn's or Beldam's) hair and tail chain this frame with the character's position pos. */
void animPoseVivianMain(s32 poseId, Vec* pos) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    AnimationPose* pose = &wp->poses[poseId];

    pose->flags |= ANIM_POSE_FLAG_VIVIAN;
    pose->matrix[0][3] = pos->x;
    pose->matrix[1][3] = pos->y;
    pose->matrix[2][3] = pos->z;
}

/** Which of the chain-haired characters pose poseId is: 0 none, 1 Vivian, 2 Marilyn, 3 Beldam. */
s32 animPoseGetVivianType(s32 poseId) {
    AnimationPose* pose = &wp->poses[poseId];
    return pose->vivianType;
}

/** Sets a callback called with userData before each group of pose poseId is drawn. */
void animPoseSetDispCallBack(s32 poseId, void* callback, void* userData) {
    AnimationPose* pose = &wp->poses[poseId];
    pose->dispCallback = callback;
    pose->dispUserDataCallback = userData;
}

/**
 * Evaluates a pose's animation; shared paper poses evaluate into the float scratch buffer instead of their own
 * vertex buffers.
 */
inline void animPoseMainSub(AnimationPose* pose) {
    s32 id = (u32)((u8*)pose - (u8*)wp->poses) / sizeof(AnimationPose);
    if (pose->typeFlags & ANIM_POSE_TYPE_SHARED_PAPER) {
        AnimationPoseData* data = animPoseGetBaseData(pose);
        s32 posNum = data->bufferPosNum;
        s32 nrmNum = data->bufferNrmNum;
        if (posNum + nrmNum <= wp->floatScratchRP) {
            if (wp->floatScratchWP + (posNum + nrmNum) > wp->floatScratchRP) {
                wp->floatScratchWP = 0;
            }
            wp->useFloatScratch = 1;
            wp->vtxArrayPos = &wp->floatScratch[wp->floatScratchWP];
            wp->floatScratchWP += posNum;
            wp->vtxArrayNrm = &wp->floatScratch[wp->floatScratchWP];
            wp->floatScratchWP += nrmNum;
        }
        animPoseMain(id);
        wp->useFloatScratch = 0;
    } else {
        animPoseMain(id);
    }
}

/**
 * Draws one shape shapeId of pose poseId on its own (evaluating the pose first if needed),
 * saving and restoring the driver's current draw state around it.
 */
void animPoseDrawShape(s32 poseId, s32 shapeId) {
#ifdef TARGET_PORT
    PORT_APJ_SETTLE(poseId);
#endif
    AnimationPose* pose;
    GXTexObj* texObj0;
    GXTexObj* texObj1;
    GXTexObj* curTexObj;
    void* texData0;
    void* texData1;
    void* curTexData;
    Mtx* paperMtx0;
    Mtx* paperMtx1;
    Mtx* paperMtx2;
    AnimationPose* curPose;
    AnimData* curAnimData;
    AnimationPoseData* curPoseData;
    u32 d8;
    u32 dc;

    pose = &wp->poses[poseId];
    curPose = wp->curPose;
    curAnimData = wp->curAnimData;
    curPoseData = wp->curPoseData;
    texObj0 = wp->texObjs[0];
    texObj1 = wp->texObjs[1];
    curTexObj = wp->curTexObj;
    texData0 = wp->texDatas[0];
    texData1 = wp->texDatas[1];
    curTexData = wp->curTexData;
    paperMtx0 = wp->paperMtxPtr[0];
    paperMtx1 = wp->paperMtxPtr[1];
    paperMtx2 = wp->paperMtxPtr[2];
    d8 = wp->paperTexMode0;
    dc = wp->paperTexMode1;

    wp->curPose = pose;
    wp->curAnimData = animPoseGetBaseData(pose)->anims[pose->animId].data;
    wp->curPoseData = animPoseGetBaseData(pose);
    wp->texObjs[0] = NULL;
    wp->texObjs[1] = NULL;
    wp->curTexObj = NULL;
    wp->texDatas[0] = NULL;
    wp->texDatas[1] = NULL;
    wp->curTexData = NULL;
    wp->paperMtxPtr[0] = NULL;
    wp->paperMtxPtr[1] = NULL;
    wp->paperMtxPtr[2] = NULL;
    wp->paperTexMode0 = 0;
    wp->paperTexMode1 = 0;

    if (pose->lastFrameZero == -1) {
        animPoseMainSub(pose);
    }
#ifdef TARGET_PORT
    s_nanim_block++;
#endif
    renderProc(shapeId, pose->keyframeIdx);
#ifdef TARGET_PORT
    s_nanim_block--;
#endif

    wp->curPose = curPose;
    wp->curAnimData = curAnimData;
    wp->curPoseData = curPoseData;
    wp->texObjs[0] = texObj0;
    wp->texObjs[1] = texObj1;
    wp->curTexObj = curTexObj;
    wp->texDatas[0] = texData0;
    wp->texDatas[1] = texData1;
    wp->curTexData = curTexData;
    wp->paperMtxPtr[0] = paperMtx0;
    wp->paperMtxPtr[1] = paperMtx1;
    wp->paperMtxPtr[2] = paperMtx2;
    wp->paperTexMode0 = d8;
    wp->paperTexMode1 = dc;
}

/** Returns the index of the shape named name in pose poseId's animation file, or -1. */
s32 animPoseGetShapeIdx(s32 poseId, const char* name) {
    AnimationPoseData* data;
    AnimPoseShape* shape;
    s32 i;

    data = animPoseGetAnimBaseDataPtr(poseId);
    shape = data->shapes;
    for (i = 0; i < data->shapeCount; i++, shape++) {
        if (!strcmp(shape->name, name)) {
            return i;
        }
    }
    return -1;
}

/** Returns the index of the group named name in pose poseId's animation file, or -1. */
s32 animPoseGetGroupIdx(s32 poseId, const char* name) {
    AnimationPoseData* data;
    AnimPoseGroup* group;
    s32 i;

    data = animPoseGetAnimBaseDataPtr(poseId);
    group = data->groups;
    for (i = 0; i < data->groupCount; i++, group++) {
        if (!strcmp(group->name, name)) {
            return i;
        }
    }
    return -1;
}

/** Returns the name of group group of pose poseId's animation file. */
const char* animPoseGetGroupName(s32 poseId, s32 group) {
    return animPoseGetAnimBaseDataPtr(poseId)->groups[group].name;
}

// .bss definitions last, reverse target order: emitted g_modeling_mtx_stack, work, tanfTbl as in the target
// (asm references alone would order them by first use)
#if VERSION >= VERSION_JP
f32 tanfTbl[0xB2];
AnimationWork work;
Mtx g_modeling_mtx_stack[32];
#endif
