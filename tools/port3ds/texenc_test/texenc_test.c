/* Host test of the GameCube texel encoders (port3ds/game/gx/gx_texenc.c).
 *
 * For each format: random texels in the format's own bits are decoded with a reference decoder written from the
 * format description (the same expansion as gx_tex_decode_rgba8), encoded again, and the bytes must match.
 * RGB5A3 texels in the 3-bit alpha form with alpha 7 decode to alpha 255 and encode in the opaque form, so the
 * generator leaves them out. A size that is not a whole number of tiles is checked for its byte count.
 * Run: tools/port3ds/texenc_test/build.sh && build/texenc_test/texenc_test */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gx_texenc.h"

static uint32_t s_rng = 12345u;
static uint32_t rnd(void) {
    s_rng = s_rng * 1103515245u + 12345u;
    return s_rng >> 8;
}

static void put(uint8_t* out, uint32_t w, uint32_t x, uint32_t y, const uint8_t* c) {
    memcpy(out + ((size_t)y * w + x) * 4, c, 4);
}

static void c565(uint16_t v, uint8_t* c) {
    c[0] = (uint8_t)((v >> 11 & 31) * 255 / 31);
    c[1] = (uint8_t)((v >> 5 & 63) * 255 / 63);
    c[2] = (uint8_t)((v & 31) * 255 / 31);
    c[3] = 255;
}

static void c5a3(uint16_t v, uint8_t* c) {
    if (v & 0x8000) {
        c[0] = (uint8_t)((v >> 10 & 31) * 255 / 31);
        c[1] = (uint8_t)((v >> 5 & 31) * 255 / 31);
        c[2] = (uint8_t)((v & 31) * 255 / 31);
        c[3] = 255;
    } else {
        c[0] = (uint8_t)((v >> 8 & 15) * 17);
        c[1] = (uint8_t)((v >> 4 & 15) * 17);
        c[2] = (uint8_t)((v & 15) * 17);
        c[3] = (uint8_t)((v >> 12 & 7) * 255 / 7);
    }
}

/* Reference decoder: w, h whole tiles. */
static void decode(const uint8_t* p, uint32_t w, uint32_t h, uint32_t fmt, uint8_t* out) {
    uint32_t bw = fmt == GXE_I4 || fmt == GXE_I8 || fmt == GXE_IA4 ? 8 : 4;
    uint32_t bh = fmt == GXE_I4 ? 8 : 4;
    for (uint32_t by = 0; by < h; by += bh) {
        for (uint32_t bx = 0; bx < w; bx += bw) {
            for (uint32_t i = 0; i < bw * bh; i++) {
                uint32_t x = bx + i % bw, y = by + i / bw;
                uint8_t c[4];
                switch (fmt) {
                case GXE_I4: {
                    uint8_t v = (uint8_t)(((i & 1) ? p[i / 2] & 15 : p[i / 2] >> 4) * 17);
                    c[0] = c[1] = c[2] = c[3] = v;
                    break;
                }
                case GXE_I8: c[0] = c[1] = c[2] = c[3] = p[i]; break;
                case GXE_IA4:
                    c[0] = c[1] = c[2] = (uint8_t)((p[i] & 15) * 17);
                    c[3] = (uint8_t)((p[i] >> 4) * 17);
                    break;
                case GXE_IA8:
                    c[0] = c[1] = c[2] = p[i * 2 + 1];
                    c[3] = p[i * 2];
                    break;
                case GXE_RGB565: c565((uint16_t)(p[i * 2] << 8 | p[i * 2 + 1]), c); break;
                case GXE_RGB5A3: c5a3((uint16_t)(p[i * 2] << 8 | p[i * 2 + 1]), c); break;
                default:
                    c[3] = p[i * 2];
                    c[0] = p[i * 2 + 1];
                    c[1] = p[32 + i * 2];
                    c[2] = p[32 + i * 2 + 1];
                    break;
                }
                put(out, w, x, y, c);
            }
            p += fmt == GXE_RGBA8 ? 64 : 32;
        }
    }
}

static void gen(uint8_t* raw, uint32_t bytes, uint32_t fmt) {
    for (uint32_t i = 0; i < bytes; i++) {
        raw[i] = (uint8_t)rnd();
    }
    if (fmt == GXE_RGB5A3) {
        for (uint32_t i = 0; i < bytes; i += 2) {
            if (!(raw[i] & 0x80) && (raw[i] >> 4 & 7) == 7) {
                raw[i] &= 0xEF; /* alpha 7 -> 6 in the 3-bit form */
            }
        }
    }
}

int main(void) {
    static const uint32_t fmts[] = {GXE_I4, GXE_I8, GXE_IA4, GXE_IA8, GXE_RGB565, GXE_RGB5A3, GXE_RGBA8};
    static const char* names[] = {"I4", "I8", "IA4", "IA8", "RGB565", "RGB5A3", "RGBA8"};
    int fails = 0;
    const uint32_t w = 64, h = 32;
    uint8_t* raw = malloc(w * h * 4);
    uint8_t* rgba = malloc(w * h * 4);
    uint8_t* enc = malloc(w * h * 4 + 64);
    for (int f = 0; f < 7; f++) {
        uint32_t fmt = fmts[f], bytes = gx_texenc_size(w, h, fmt);
        for (int round = 0; round < 20; round++) {
            gen(raw, bytes, fmt);
            decode(raw, w, h, fmt, rgba);
            memset(enc, 0xCD, bytes + 64);
            uint32_t n = gx_texenc_rgba8(rgba, w, h, fmt, enc);
            if (n != bytes || memcmp(raw, enc, bytes) != 0 || enc[bytes] != 0xCD) {
                uint32_t k = 0;
                while (k < bytes && raw[k] == enc[k]) {
                    k++;
                }
                printf("FAIL %s round %d: %u bytes (want %u), first difference at %u (%02X, want %02X)\n", names[f],
                       round, (unsigned)n, (unsigned)bytes, (unsigned)k, enc[k], raw[k]);
                fails++;
                break;
            }
        }
        /* a partial tile: 13 x 7 */
        uint32_t want = gx_texenc_size(13, 7, fmt);
        memset(enc, 0xCD, w * h * 4);
        uint32_t n = gx_texenc_rgba8(rgba, 13, 7, fmt, enc);
        if (n != want || enc[want] != 0xCD) {
            printf("FAIL %s 13x7: %u bytes, want %u\n", names[f], (unsigned)n, (unsigned)want);
            fails++;
        }
        printf("%s: %s\n", names[f], fails ? "checked" : "ok");
    }
    if (gx_texenc_rgba8(rgba, 8, 8, 0xE, enc) != 0 || gx_texenc_size(8, 8, 0xE) != 0) {
        printf("FAIL: an unsupported format was encoded\n");
        fails++;
    }
    free(raw);
    free(rgba);
    free(enc);
    printf("%s\n", fails ? "FAILED" : "all ok");
    return fails != 0;
}
