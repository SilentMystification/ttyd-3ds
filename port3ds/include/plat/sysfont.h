/* The console's own system font (the 3DS shared font, mapped from the system by APT), for text the port must draw
 * without shipping a font: the game's ROM font stand-in (game/os_font.c). Game agnostic.
 *
 * plat_sysfont_glyph renders one Unicode code point into an 8-bit coverage cell (0 = empty, 255 = full), out[w * h],
 * row-major, top row first. The font's cell is scaled so that its height becomes h. center 1: the glyph's ink is
 * centred horizontally in the cell; center 0: the glyph starts at column 1, as proportional text.
 * Returns the scaled advance width in pixels (>= 1), or -1 when there is no system font or it has no glyph for the code
 * point (the cell is then left empty). The first call maps the font (fontEnsureMapped). */
#ifndef PLAT_SYSFONT_H
#define PLAT_SYSFONT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int plat_sysfont_glyph(uint32_t ucs, uint8_t* out, int w, int h, int center);

#ifdef __cplusplus
}
#endif

#endif
