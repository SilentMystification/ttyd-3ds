/* The console's system font (include/plat/sysfont.h): glyphs of the 3DS shared font, read from its texture sheets
 * on the CPU and scaled into a caller's coverage cell. Used once at boot by the JP build's ROM font
 * (game/os_font.c), so it favours simple code over speed.
 *
 * Sheet layout (the TGLP block): nRows x nLines glyph cells per sheet, each cellWidth x cellHeight with a 1-pixel
 * border, so glyph (col, row) starts at (col * (cellWidth + 1) + 1, row * (cellHeight + 1) + 1) in the sheet as
 * libctru's fontCalcGlyphPos addresses it (texcoord top = 1 - y / sheetHeight). The PICA200 stores a texture's rows
 * from t = 0 upwards and t = 1 - y / height is image row y, so image row y is memory row y; within a row of 8x8 tiles
 * the pixels of a tile are in Morton order, 4-bit formats low nibble first. */
#include <3ds.h>
#include <string.h>

#include "plat/sysfont.h"
#include "plat_internal.h"

#define SYSFONT_MAX 64 /* the largest cell side */

static int s_state; /* 0 not tried, 1 mapped, -1 unavailable */

static int font_ready(void) {
    if (s_state == 0) {
        s_state = R_SUCCEEDED(fontEnsureMapped()) && fontGetSystemFont() != NULL ? 1 : -1;
        if (s_state < 0) {
            PLOG_W("sysfont: the system font is not available");
        } else {
            const TGLP_s* t = fontGetGlyphInfo(NULL);
            PLOG_I("sysfont: system font: cell %ux%u baseline %u, %u sheets %ux%u format %u", t->cellWidth,
                   t->cellHeight, t->baselinePos, t->nSheets, t->sheetWidth, t->sheetHeight, t->sheetFmt);
        }
    }
    return s_state > 0;
}

static unsigned morton8(unsigned x, unsigned y) {
    static const uint8_t xl[8] = {0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15};
    static const uint8_t yl[8] = {0x00, 0x02, 0x08, 0x0A, 0x20, 0x22, 0x28, 0x2A};
    return xl[x & 7] + yl[y & 7];
}

/* Coverage 0..255 of sheet pixel (x, y) (image coordinates, top row 0), or 0 for an unknown format. */
static unsigned sheet_px(const uint8_t* sheet, const TGLP_s* t, unsigned x, unsigned y) {
    unsigned idx = ((y >> 3) * (t->sheetWidth >> 3) + (x >> 3)) * 64 + morton8(x, y);
    switch (t->sheetFmt) {
    case GPU_A4:
    case GPU_L4: {
        uint8_t b = sheet[idx >> 1];
        return ((idx & 1) ? b >> 4 : b & 15) * 17;
    }
    case GPU_A8:
    case GPU_L8: return sheet[idx];
    case GPU_LA4: return (sheet[idx] & 15) * 17; /* the alpha nibble */
    case GPU_LA8: return sheet[idx * 2];         /* the alpha byte (A, then L in memory) */
    default: return 0;
    }
}

int plat_sysfont_glyph(uint32_t ucs, uint8_t* out, int w, int h, int center) {
    memset(out, 0, (size_t)w * (size_t)h);
    if (!font_ready() || ucs == 0) {
        return -1;
    }
    CFNT_s* font = fontGetSystemFont();
    const FINF_s* finf = fontGetInfo(font);
    const TGLP_s* t = finf->tglp;
    int gi = fontGlyphIndexFromCodePoint(font, ucs);
    if (gi < 0 || (gi == finf->alterCharIndex && ucs != '?')) {
        return -1; /* not in the font: the replacement glyph would stand for it */
    }
    const charWidthInfo_s* cw = fontGetCharWidthInfo(font, gi);
    unsigned per_sheet = (unsigned)t->nRows * t->nLines;
    unsigned sheet_no = (unsigned)gi / per_sheet, n = (unsigned)gi % per_sheet;
    if (per_sheet == 0 || sheet_no >= t->nSheets) {
        return -1;
    }
    const uint8_t* sheet = (const uint8_t*)fontGetGlyphSheetTex(font, (int)sheet_no);
    unsigned x0 = (n % t->nRows) * (t->cellWidth + 1u) + 1u, y0 = (n / t->nRows) * (t->cellHeight + 1u) + 1u;
    float k = (float)h / (float)t->cellHeight;
    float gw = (float)cw->glyphWidth;
    float ox = center ? ((float)w - gw * k) * 0.5f : 1.0f + (float)cw->left * k;
    /* 3x3 samples a cell pixel, each the nearest sheet pixel: the sheet column and row of every sample, -1 outside
     * the glyph */
    static const float sub[3] = {1.0f / 6.0f, 0.5f, 5.0f / 6.0f};
    int sxs[SYSFONT_MAX * 3], sys[SYSFONT_MAX * 3];
    if (w > SYSFONT_MAX || h > SYSFONT_MAX) {
        return -1;
    }
    for (int d = 0; d < w * 3; d++) {
        float sx = ((float)(d / 3) + sub[d % 3] - ox) / k;
        sxs[d] = sx < 0.0f || sx >= gw ? -1 : (int)(x0 + (unsigned)sx);
    }
    for (int d = 0; d < h * 3; d++) {
        float sy = ((float)(d / 3) + sub[d % 3]) / k;
        sys[d] = sy < 0.0f || sy >= (float)t->cellHeight ? -1 : (int)(y0 + (unsigned)sy);
    }
    for (int dy = 0; dy < h; dy++) {
        for (int dx = 0; dx < w; dx++) {
            unsigned sum = 0;
            for (int j = 0; j < 3; j++) {
                int y = sys[dy * 3 + j];
                for (int i = 0; i < 3 && y >= 0; i++) {
                    int x = sxs[dx * 3 + i];
                    if (x >= 0) {
                        sum += sheet_px(sheet, t, (unsigned)x, (unsigned)y);
                    }
                }
            }
            out[dy * w + dx] = (uint8_t)(sum / 9u);
        }
    }
    int adv = (int)((float)cw->charWidth * k + 0.5f);
    return adv > 0 ? adv : 1;
}
