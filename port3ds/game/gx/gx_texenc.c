/* GameCube texel encoders (gx_texenc.h). Shifts only: every quantisation is the inverse of the decoder's
 * expansion (v * 255 / 31, v * 255 / 63, v * 17, v * 255 / 7), so a decoded texel encodes back to its bits. */
#include <stddef.h>

#include "gx_texenc.h"

static inline uint32_t lum(const uint8_t* c) { return ((uint32_t)c[0] * 77u + (uint32_t)c[1] * 150u + (uint32_t)c[2] * 29u) >> 8; }

static inline uint16_t enc565(const uint8_t* c) {
    return (uint16_t)((uint32_t)(c[0] >> 3) << 11 | (uint32_t)(c[1] >> 2) << 5 | (uint32_t)(c[2] >> 3));
}

static inline uint16_t enc5a3(const uint8_t* c) {
    if ((c[3] >> 5) == 7) {
        return (uint16_t)(0x8000u | (uint32_t)(c[0] >> 3) << 10 | (uint32_t)(c[1] >> 3) << 5 | (uint32_t)(c[2] >> 3));
    }
    return (uint16_t)((uint32_t)(c[3] >> 5) << 12 | (uint32_t)(c[0] >> 4) << 8 | (uint32_t)(c[1] >> 4) << 4 |
                      (uint32_t)(c[2] >> 4));
}

static int tile_of(uint32_t fmt, uint32_t* bw, uint32_t* bh, uint32_t* bytes) {
    switch (fmt) {
    case GXE_I4: *bw = 8; *bh = 8; *bytes = 32; return 1;
    case GXE_I8:
    case GXE_IA4: *bw = 8; *bh = 4; *bytes = 32; return 1;
    case GXE_IA8:
    case GXE_RGB565:
    case GXE_RGB5A3: *bw = 4; *bh = 4; *bytes = 32; return 1;
    case GXE_RGBA8: *bw = 4; *bh = 4; *bytes = 64; return 1;
    default: return 0;
    }
}

uint32_t gx_texenc_size(uint32_t w, uint32_t h, uint32_t fmt) {
    uint32_t bw, bh, tb;
    if (!tile_of(fmt, &bw, &bh, &tb)) {
        return 0;
    }
    const uint32_t bws = bw == 8 ? 3u : 2u, bhs = bh == 8 ? 3u : 2u;
    return ((w + bw - 1) >> bws) * ((h + bh - 1) >> bhs) * tb;
}

uint32_t gx_texenc_rgba8(const uint8_t* rgba, uint32_t w, uint32_t h, uint32_t fmt, uint8_t* out) {
    uint32_t bw, bh, tb;
    if (w == 0 || h == 0 || !tile_of(fmt, &bw, &bh, &tb)) {
        return 0;
    }
    uint8_t* p = out;
    const uint32_t bws = bw == 8 ? 3u : 2u;
    for (uint32_t by = 0; by < h; by += bh) {
        for (uint32_t bx = 0; bx < w; bx += bw) {
            for (uint32_t i = 0; i < bw * bh; i++) {
                uint32_t x = bx + (i & (bw - 1)), y = by + (i >> bws);
                if (x >= w) {
                    x = w - 1;
                }
                if (y >= h) {
                    y = h - 1;
                }
                const uint8_t* c = rgba + ((size_t)y * w + x) * 4;
                switch (fmt) {
                case GXE_I4: {
                    uint8_t v = (uint8_t)(lum(c) >> 4);
                    if (i & 1) {
                        p[i >> 1] = (uint8_t)((p[i >> 1] & 0xF0u) | v);
                    } else {
                        p[i >> 1] = (uint8_t)(v << 4);
                    }
                    break;
                }
                case GXE_I8: p[i] = (uint8_t)lum(c); break;
                case GXE_IA4: p[i] = (uint8_t)((c[3] >> 4) << 4 | (lum(c) >> 4)); break;
                case GXE_IA8:
                    p[i * 2] = c[3];
                    p[i * 2 + 1] = (uint8_t)lum(c);
                    break;
                case GXE_RGB565: {
                    uint16_t v = enc565(c);
                    p[i * 2] = (uint8_t)(v >> 8);
                    p[i * 2 + 1] = (uint8_t)v;
                    break;
                }
                case GXE_RGB5A3: {
                    uint16_t v = enc5a3(c);
                    p[i * 2] = (uint8_t)(v >> 8);
                    p[i * 2 + 1] = (uint8_t)v;
                    break;
                }
                default: /* GXE_RGBA8: 32 bytes A R, then 32 bytes G B */
                    p[i * 2] = c[3];
                    p[i * 2 + 1] = c[0];
                    p[32 + i * 2] = c[1];
                    p[32 + i * 2 + 1] = c[2];
                    break;
                }
            }
            p += tb;
        }
    }
    return (uint32_t)(p - out);
}
