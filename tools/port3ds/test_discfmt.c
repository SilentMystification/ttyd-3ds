/* Host test of the disc image formats and the pick (port3ds/plat/discfmt.c). Synthetic headers only: no game data.
 *   cc -O1 -Wall -Iport3ds/include tools/port3ds/test_discfmt.c port3ds/plat/discfmt.c -o build/test_discfmt && build/test_discfmt */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat/discfmt.h"

static int s_fail;
#define CHECK(c)                                                              \
    do {                                                                      \
        if (!(c)) {                                                           \
            printf("FAIL line %d: %s\n", __LINE__, #c);                       \
            s_fail++;                                                         \
        }                                                                     \
    } while (0)

typedef struct {
    const uint8_t* p;
    uint64_t n;
} Mem;

static int32_t mem_read(void* ctx, uint64_t off, void* buf, uint32_t n) {
    const Mem* m = ctx;
    if (off >= m->n) {
        return 0;
    }
    if (n > m->n - off) {
        n = (uint32_t)(m->n - off);
    }
    memcpy(buf, m->p + off, n);
    return (int32_t)n;
}

static void be32w(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}
static void le32w(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void make_head(uint8_t* h, const char* id, int rev) {
    memset(h, 0, DISCFMT_HEAD);
    memcpy(h, id, 6);
    h[7] = (uint8_t)rev;
    be32w(h + 0x1C, 0xC2339F3Du);
}

/* Opens a buffer and fills a candidate the way the platform does. */
static void probe(DiscCand* c, const char* name, int64_t mtime, const uint8_t* buf, uint64_t n) {
    Mem m = {buf, n};
    DiscfmtInfo info;
    const char* why = "";
    memset(c, 0, sizeof(*c));
    snprintf(c->name, sizeof(c->name), "%s", name);
    c->mtime = mtime;
    Discfmt* d = discfmt_open(mem_read, &m, n, &info, &why);
    c->kind = info.kind;
    if (d == NULL) {
        snprintf(c->reject, sizeof(c->reject), "%s (%s)", why, discfmt_kind_name(info.kind));
        return;
    }
    memcpy(c->id, info.id, 7);
    c->revision = info.revision;
    discfmt_close(d);
}

int main(void) {
    static uint8_t us[0x440], jp[0x440], eu[0x440], eu1[0x440], bad[0x440], shortf[0x100], rvz[0x440], wii[0x440], junk[0x440];
    make_head(us, "G8ME01", 0);
    make_head(jp, "G8MJ01", 0);
    make_head(eu, "G8MP01", 0);
    make_head(eu1, "G8MP01", 1);
    make_head(bad, "G8ME01", 0);
    be32w(bad + 0x1C, 0); /* no disc magic */
    memset(shortf, 7, sizeof(shortf));
    make_head(rvz, "G8ME01", 0);
    memcpy(rvz, "RVZ\x01", 4);
    make_head(wii, "RSPE01", 0);
    be32w(wii + 0x18, 0x5D1C9EA3u);
    memset(junk, 0xAB, sizeof(junk));

    /* a fake CISO: 2 MiB blocks, the header block of the disc in block 0, block 1 a hole, block 2 present */
    uint32_t bs = 0x200000u;
    uint64_t ciso_n = 0x8000u + 2ull * bs;
    uint8_t* ciso = calloc(1, ciso_n);
    memcpy(ciso, "CISO", 4);
    le32w(ciso + 4, bs);
    ciso[8 + 0] = 1;
    ciso[8 + 2] = 1;
    make_head(ciso + 0x8000, "G8MJ01", 0);
    memset(ciso + 0x8000 + bs + 0x10, 0x5A, 8); /* block 2 (second present block) */
    uint64_t cut_n = 0x8000u + (uint64_t)bs + 0x1000u; /* the second present block starts in the file but ends outside */
    uint8_t* ciso_cut = malloc(cut_n);
    memcpy(ciso_cut, ciso, cut_n);
    uint8_t* ciso_cut3 = malloc(0x9000u);
    memcpy(ciso_cut3, ciso, 0x9000u);
    uint8_t* ciso_cut2 = malloc(0x8000u);
    memcpy(ciso_cut2, ciso, 0x8000u);

    /* CISO reads: block 0, the hole, block 2, and across the block border */
    {
        Mem m = {ciso, ciso_n};
        DiscfmtInfo info;
        const char* why;
        Discfmt* d = discfmt_open(mem_read, &m, ciso_n, &info, &why);
        CHECK(d != NULL);
        CHECK(info.kind == DISCFMT_CISO && strcmp(info.id, "G8MJ01") == 0 && info.logical_size == 3ull * bs);
        uint8_t b[16];
        CHECK(discfmt_read(d, bs + 100, b, 16) == 16 && b[0] == 0 && b[15] == 0);
        CHECK(discfmt_read(d, 2ull * bs + 0x10, b, 8) == 8 && b[0] == 0x5A && b[7] == 0x5A);
        CHECK(discfmt_read(d, 3ull * bs - 8, b, 16) == 8); /* clamps at the end of the disc */
        CHECK(discfmt_read(d, 10ull * bs, b, 16) == 0);
        discfmt_close(d);
    }

    /* an inflate test: "stored" block and a fixed-Huffman block made by hand */
    {
        const uint8_t stored[] = {0x78, 0x01, 0x01, 0x03, 0x00, 0xFC, 0xFF, 'a', 'b', 'c', 0, 0, 0, 0};
        uint8_t out[8];
        CHECK(discfmt_zlib_inflate(stored, sizeof(stored), out, sizeof(out)) == 3 && memcmp(out, "abc", 3) == 0);
        CHECK(discfmt_zlib_inflate(stored, sizeof(stored), out, 2) < 0);    /* output bound */
        CHECK(discfmt_zlib_inflate(stored, 9, out, sizeof(out)) < 0);       /* cut short */
        /* zlib.compress(b"hello hello hello hello") */
        const uint8_t fixed[] = {0x78, 0x9c, 0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57, 0xc8, 0x40, 0x27, 0x01, 0x68, 0x03, 0x08, 0xb1};
        uint8_t o2[1024];
        int32_t r = discfmt_zlib_inflate(fixed, sizeof(fixed), o2, sizeof(o2));
        CHECK(r == 23 && memcmp(o2, "hello hello hello hello", 23) == 0);
        /* a dynamic-Huffman block (zlib level 9 over 878 bytes of words) */
        static const char text[] = "year boggly x paper petal thousand paper door mario boggly petal thousand woods x mario thousand paper thousand woods year door woods door mario door petal door door paper paper thousand thousand door door year boggly thousand x thousand door thousand woods year paper boggly woods door door year mario boggly year paper boggly mario year boggly year petal boggly door petal petal door paper year paper boggly woods paper x woods boggly woods paper petal paper door thousand mario thousand petal boggly x boggly x year petal mario boggly year paper woods mario thousand boggly x boggly door boggly year x mario year boggly year door mario door year petal door paper mario x woods paper thousand boggly year petal woods door paper paper petal boggly thousand door door woods mario door woods boggly door paper woods year door petal door x petal petal boggly petal year year petal";
        static const uint8_t dyn[] = {
        0x78, 0xda, 0x75, 0x53, 0xd1, 0x0e, 0x02, 0x21, 0x0c, 0xfb, 0x15, 0x7e, 0x0d, 0x03, 0x39, 0x4d,
        0x4e, 0x47, 0xb8, 0x33, 0x8e, 0xbf, 0x57, 0x19, 0x42, 0x37, 0xe1, 0x6d, 0x6c, 0x5d, 0xd7, 0x32,
        0x28, 0xd1, 0x67, 0x77, 0xa1, 0x6d, 0xdb, 0x8b, 0x63, 0x97, 0x7c, 0x8a, 0xd9, 0xa5, 0x78, 0xfa,
        0xdd, 0x9d, 0x57, 0x7a, 0x1e, 0xfe, 0x11, 0x5a, 0x32, 0x10, 0x65, 0x77, 0xf7, 0xf9, 0x46, 0x3f,
        0xb8, 0x81, 0xbd, 0x88, 0xc2, 0xf1, 0xe1, 0x10, 0x8c, 0xe9, 0x36, 0xa8, 0xf2, 0x9d, 0x5a, 0x19,
        0xe5, 0x0c, 0xe4, 0x35, 0x14, 0xea, 0x1a, 0xca, 0x59, 0x74, 0x69, 0xaa, 0x1e, 0x0c, 0x5c, 0x01,
        0x37, 0xbd, 0xcc, 0x06, 0x39, 0xd3, 0x22, 0xd4, 0xad, 0x13, 0x34, 0x0d, 0x56, 0x65, 0xfd, 0xbf,
        0x47, 0xca, 0x38, 0x5f, 0x30, 0xd5, 0x48, 0xcb, 0x80, 0x35, 0x30, 0x28, 0x34, 0x2b, 0x15, 0x92,
        0xe2, 0x76, 0x9a, 0x94, 0x1a, 0xdf, 0xd8, 0x51, 0xb7, 0x67, 0x17, 0x81, 0x52, 0x78, 0x04, 0xa0,
        0x73, 0xe5, 0x51, 0xe6, 0x19, 0x3e, 0xcb, 0x54, 0x87, 0x63, 0x2f, 0xaf, 0x2e, 0xc5, 0x6e, 0x1b,
        0x14, 0xc0, 0x8d, 0x08, 0x80, 0x95, 0x59, 0x3b, 0x1c, 0x3a, 0x61, 0x69, 0xf8, 0x5a, 0x94, 0xeb,
        0xc9, 0x8b, 0x41, 0x6b, 0x90, 0x50, 0x1b, 0x83, 0x3b, 0x18, 0xfa, 0x41, 0x2f, 0xab, 0xa5, 0xaa,
        0xdf, 0x51, 0xf1, 0x43, 0xe5, 0x1b, 0x1b, 0x98, 0x47, 0x2d};
        r = discfmt_zlib_inflate(dyn, sizeof(dyn), o2, sizeof(o2));
        CHECK(r == (int32_t)(sizeof(text) - 1) && memcmp(o2, text, sizeof(text) - 1) == 0);
        CHECK(discfmt_zlib_inflate(dyn, sizeof(dyn), o2, 100) < 0);
        CHECK(discfmt_zlib_inflate(dyn, sizeof(dyn) / 2, o2, sizeof(o2)) < 0);
        {
            uint8_t flip[sizeof(dyn)];
            int bad_ok = 0;
            for (unsigned k = 2; k < sizeof(dyn); k++) { /* no flipped byte may crash or write out of bounds */
                memcpy(flip, dyn, sizeof(dyn));
                flip[k] ^= 0x55;
                if (discfmt_zlib_inflate(flip, sizeof(flip), o2, sizeof(o2)) < 0) bad_ok++;
            }
            CHECK(bad_ok > 0);
        }
    }

    /* a GCZ with one stored (uncompressed) block holding the header, and a hostile one */
    {
        uint32_t gbs = 0x8000u;
        uint32_t nb = 2;
        uint64_t data_off = 32 + nb * 12;
        uint64_t total = data_off + 2ull * gbs;
        uint8_t* g = calloc(1, total);
        le32w(g, 0xB10BC001u);
        le32w(g + 8, (uint32_t)(2ull * gbs));
        le32w(g + 16, (uint32_t)(2ull * gbs));
        le32w(g + 24, gbs);
        le32w(g + 28, nb);
        le32w(g + 32 + 4, 0x80000000u);        /* block 0: offset 0, uncompressed */
        le32w(g + 32 + 8, gbs);                /* block 1: offset gbs, uncompressed (high bit) */
        le32w(g + 32 + 8 + 4, 0x80000000u);
        make_head(g + data_off, "G8MP01", 0);
        Mem m = {g, total};
        DiscfmtInfo info;
        const char* why;
        Discfmt* d = discfmt_open(mem_read, &m, total, &info, &why);
        CHECK(d != NULL && info.kind == DISCFMT_GCZ && strcmp(info.id, "G8MP01") == 0);
        uint8_t b[4];
        CHECK(d != NULL && discfmt_read(d, gbs - 2, b, 4) == 4);
        discfmt_close(d);
        /* block 1 points far outside the file */
        le32w(g + 32 + 8, 0x7FFFFFF0u);
        d = discfmt_open(mem_read, &m, total, &info, &why);
        CHECK(d == NULL); /* block 0's size comes from block 1's pointer: the image is refused */
        discfmt_close(d);
        /* block count too large for the file */
        le32w(g + 28, 0x00FFFFFFu);
        CHECK(discfmt_open(mem_read, &m, total, &info, &why) == NULL);
        free(g);
    }

    /* open checks */
    DiscCand c[12];
    int n = 0;
    probe(&c[n++], "TTYD (USA).iso", 100, us, sizeof(us));
    probe(&c[n++], "ttyd_jp.ciso", 200, ciso, ciso_n);
    probe(&c[n++], "pal.gcm", 300, eu, sizeof(eu));
    probe(&c[n++], "pal_rev1.iso", 400, eu1, sizeof(eu1));
    probe(&c[n++], "broken.iso", 500, bad, sizeof(bad));
    probe(&c[n++], "short.iso", 600, shortf, sizeof(shortf));
    probe(&c[n++], "game.rvz", 700, rvz, sizeof(rvz));
    probe(&c[n++], "wii.iso", 800, wii, sizeof(wii));
    probe(&c[n++], "junk.bin", 900, junk, sizeof(junk));
    probe(&c[n++], "cut.ciso", 1000, ciso_cut, cut_n);
    probe(&c[n++], "cut2.ciso", 1100, ciso_cut2, 0x8000u);
    CHECK(c[0].reject[0] == '\0' && strcmp(c[0].id, "G8ME01") == 0);
    CHECK(c[1].reject[0] == '\0' && c[1].kind == DISCFMT_CISO && strcmp(c[1].id, "G8MJ01") == 0);
    CHECK(c[4].reject[0] != '\0' && c[5].reject[0] != '\0' && c[7].reject[0] != '\0' && c[8].reject[0] != '\0');
    CHECK(c[6].reject[0] != '\0' && c[6].kind == DISCFMT_RVZ && strstr(c[6].reject, "unsupported") != NULL);
    CHECK(c[9].reject[0] == '\0'); /* only the last block is cut: it opens, the read of the cut block fails */
    {
        Mem m = {ciso_cut, cut_n};
        DiscfmtInfo info;
        const char* why;
        Discfmt* d = discfmt_open(mem_read, &m, cut_n, &info, &why);
        uint8_t b[8];
        CHECK(d != NULL && discfmt_read(d, 2ull * bs + 0x10, b, 8) == 8);      /* inside the file */
        CHECK(d != NULL && discfmt_read(d, 2ull * bs + 0x2000, b, 8) < 0);     /* the file ends first */
        discfmt_close(d);
        Mem m3 = {ciso_cut3, 0x9000u};
        CHECK(discfmt_open(mem_read, &m3, 0x9000u, &info, &why) == NULL && strstr(why, "cut short") != NULL);
    }
    CHECK(c[10].reject[0] != '\0'); /* the map says a block is there, the file ends first */

    const char* how = "";
    int near = -1;
    /* US build: the only US image is picked, the rest are refused with reasons */
    int pick = discfmt_pick(c, n, "G8ME01", 0, NULL, &near, &how);
    CHECK(pick == 0 && c[0].chosen && strcmp(how, "only match") == 0);
    CHECK(strstr(c[1].reject, "G8MJ01") != NULL && strstr(c[3].reject, "G8MP01") != NULL);
    CHECK(near == 1);
    /* JP build: the CISO */
    for (int i = 0; i < n; i++) c[i].reject[0] = '\0', c[i].chosen = 0;
    probe(&c[0], "TTYD (USA).iso", 100, us, sizeof(us));
    probe(&c[1], "ttyd_jp.ciso", 200, ciso, ciso_n);
    probe(&c[2], "pal.gcm", 300, eu, sizeof(eu));
    probe(&c[3], "pal_rev1.iso", 400, eu1, sizeof(eu1));
    probe(&c[4], "broken.iso", 500, bad, sizeof(bad));
    probe(&c[5], "short.iso", 600, shortf, sizeof(shortf));
    probe(&c[6], "game.rvz", 700, rvz, sizeof(rvz));
    probe(&c[7], "wii.iso", 800, wii, sizeof(wii));
    probe(&c[8], "junk.bin", 900, junk, sizeof(junk));
    probe(&c[9], "cut.ciso", 1000, ciso_cut, cut_n);
    probe(&c[10], "cut2.ciso", 1100, ciso_cut2, 0x8000u);
    CHECK(discfmt_pick(c, n, "G8MJ01", 0, NULL, NULL, &how) == 9 && strcmp(how, "newest") == 0);
    /* EU build: revision 0 only */
    for (int i = 0; i < n; i++) c[i].chosen = 0;
    for (int i = 0; i < n; i++) if (strstr(c[i].reject, "build needs") != NULL) c[i].reject[0] = '\0';
    CHECK(discfmt_pick(c, n, "G8MP01", 0, NULL, NULL, &how) == 2);
    /* nothing for the build: -1 and near is set */
    {
        DiscCand k[2];
        probe(&k[0], "a.iso", 1, us, sizeof(us));
        probe(&k[1], "b.iso", 2, jp, sizeof(jp));
        CHECK(discfmt_pick(k, 2, "G8MP01", 0, NULL, &near, &how) == -1 && near == 0);
        CHECK(discfmt_pick(k, 0, "G8MP01", 0, NULL, &near, &how) == -1 && near == -1);
        probe(&k[0], "rev1.iso", 1, eu1, sizeof(eu1));
        CHECK(discfmt_pick(k, 1, "G8MP01", 0, NULL, &near, &how) == -1 && strstr(k[0].reject, "revision 1") != NULL);
    }
    /* several US images: newest wins, a configured name beats newest (any case), ties go to the smaller name */
    {
        DiscCand k[4];
        probe(&k[0], "old.iso", 10, us, sizeof(us));
        probe(&k[1], "New.iso", 30, us, sizeof(us));
        probe(&k[2], "mid.iso", 20, us, sizeof(us));
        probe(&k[3], "other.iso", 99, jp, sizeof(jp));
        CHECK(discfmt_pick(k, 4, "G8ME01", 0, NULL, NULL, &how) == 1 && strcmp(how, "newest") == 0);
        CHECK(strstr(k[0].reject, "newer") != NULL && strstr(k[3].reject, "G8MJ01") != NULL);
        for (int i = 0; i < 4; i++) k[i].reject[0] = '\0';
        probe(&k[0], "old.iso", 10, us, sizeof(us));
        probe(&k[1], "New.iso", 30, us, sizeof(us));
        probe(&k[2], "mid.iso", 20, us, sizeof(us));
        probe(&k[3], "other.iso", 99, jp, sizeof(jp));
        CHECK(discfmt_pick(k, 4, "G8ME01", 0, "MID.ISO", NULL, &how) == 2 && strstr(how, "disc.txt") != NULL);
        probe(&k[0], "b.iso", 10, us, sizeof(us));
        probe(&k[1], "a.iso", 10, us, sizeof(us));
        k[2].reject[0] = k[3].reject[0] = 'x';
        CHECK(discfmt_pick(k, 4, "G8ME01", 0, NULL, NULL, &how) == 1);
    }

    free(ciso);
    free(ciso_cut);
    free(ciso_cut2);
    free(ciso_cut3);
    printf(s_fail == 0 ? "test_discfmt: all passed\n" : "test_discfmt: %d FAILED\n", s_fail);
    return s_fail != 0;
}
