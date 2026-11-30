/* GameCube texel encoders (the inverse of gx_tex_decode_rgba8) for the copy-target read-back of gx_tex.c.
 *
 * A GXCopyTex result lives in a PICA render target, not in game memory. When the port must give such a target
 * up while the game can still sample its address, it reads the target back and writes the pixels to the
 * address in the GameCube layout, so the normal texture path decodes the same picture from game memory.
 *
 * Plain C, no port headers: built for the host by tools/port3ds/texenc_test/build.sh. */
#ifndef GX_TEXENC_H
#define GX_TEXENC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* GameCube texture formats the encoder writes (GX_TF_* values). */
enum {
    GXE_I4 = 0x0,
    GXE_I8 = 0x1,
    GXE_IA4 = 0x2,
    GXE_IA8 = 0x3,
    GXE_RGB565 = 0x4,
    GXE_RGB5A3 = 0x5,
    GXE_RGBA8 = 0x6,
};

/* Bytes the w x h texture takes in format fmt (whole tiles), 0 when fmt is not one of GXE_*. */
uint32_t gx_texenc_size(uint32_t w, uint32_t h, uint32_t fmt);

/* Encodes w x h RGBA8 rows (R, G, B, A bytes) into fmt's tiled big-endian layout at `out` (gx_texenc_size bytes;
 * texels of a partial tile past the edge repeat the edge texel). Returns the bytes written, 0 when fmt is not
 * one of GXE_*. A colour that the decoder produced from fmt encodes back to the same texel bits. */
uint32_t gx_texenc_rgba8(const uint8_t* rgba, uint32_t w, uint32_t h, uint32_t fmt, uint8_t* out);

#ifdef __cplusplus
}
#endif

#endif
