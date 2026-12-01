/* Disc image formats and the pick among several images (see include/plat/discfmt.h). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat/discfmt.h"

#define GC_MAGIC 0xC2339F3Du
#define WII_MAGIC 0x5D1C9EA3u
#define CISO_HEADER 0x8000u
#define CISO_MAX_BLOCKS 0x7FF8u
#define GCZ_HEADER 32u
#define GCZ_PAGE 512u
#define GCZ_MAX_BLOCKS (1u << 20)
#define GCZ_UNCOMPRESSED (1ull << 63)
#define MAX_BLOCK (64u * 1024u * 1024u)
#define GCZ_MAX_BLOCK (1024u * 1024u)

struct Discfmt {
    DiscfmtRead rd;
    void* ctx;
    uint64_t file_size;
    DiscfmtKind kind;
    uint64_t logical;
    uint32_t block;
    uint32_t nblocks;
    /* CISO: the physical block number of each block, 0xFFFF for a hole */
    uint16_t* phys;
    /* GCZ */
    uint64_t comp_size;
    uint64_t data_off;
    uint64_t ptr_page[GCZ_PAGE + 1]; /* block pointers [page_base, page_base + page_cnt) */
    uint8_t ptr_raw[(GCZ_PAGE + 1) * 8]; /* the page as read (here, not on the stack: 4 KiB on the 16 KiB file thread) */
    uint32_t page_base, page_cnt;
    uint8_t* cbuf;
    uint8_t* dbuf;
    int64_t dblk; /* the block in dbuf, -1 none */
};

static uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t le64(const uint8_t* p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }
static uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

const char* discfmt_kind_name(DiscfmtKind k) {
    switch (k) {
    case DISCFMT_ISO: return "ISO";
    case DISCFMT_CISO: return "CISO";
    case DISCFMT_GCZ: return "GCZ";
    case DISCFMT_RVZ: return "RVZ";
    case DISCFMT_WIA: return "WIA";
    default: return "unknown";
    }
}

/* ---- inflate (RFC 1951), bounded on both sides ---- */

typedef struct {
    const uint8_t* src;
    uint32_t n, pos;
    uint32_t bitbuf;
    int bitcnt;
    uint8_t* dst;
    uint32_t cap, out;
} Inf;

typedef struct {
    int16_t count[16];
    int16_t symbol[288];
} Huff;

static int inf_bits(Inf* s, int need) {
    uint32_t v = s->bitbuf;
    while (s->bitcnt < need) {
        if (s->pos >= s->n) {
            return -1;
        }
        v |= (uint32_t)s->src[s->pos++] << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = v >> need;
    s->bitcnt -= need;
    return (int)(v & ((1u << need) - 1u));
}

static int inf_decode(Inf* s, const Huff* h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        int b = inf_bits(s, 1);
        if (b < 0) {
            return -1;
        }
        code |= b;
        int count = h->count[len];
        if (code - count < first) {
            return h->symbol[index + (code - first)];
        }
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -2;
}

static int inf_construct(Huff* h, const int16_t* length, int n) {
    int16_t offs[16];
    for (int i = 0; i <= 15; i++) {
        h->count[i] = 0;
    }
    for (int i = 0; i < n; i++) {
        h->count[length[i]]++;
    }
    if (h->count[0] == n) {
        return 0;
    }
    int left = 1;
    for (int len = 1; len <= 15; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) {
            return left;
        }
    }
    offs[1] = 0;
    for (int len = 1; len < 15; len++) {
        offs[len + 1] = (int16_t)(offs[len] + h->count[len]);
    }
    for (int i = 0; i < n; i++) {
        if (length[i] != 0) {
            h->symbol[offs[length[i]]++] = (int16_t)i;
        }
    }
    return left;
}

static const int16_t k_lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const int16_t k_lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const int16_t k_dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const int16_t k_dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static int inf_codes(Inf* s, const Huff* lc, const Huff* dc) {
    for (;;) {
        int sym = inf_decode(s, lc);
        if (sym < 0) {
            return -1;
        }
        if (sym < 256) {
            if (s->out >= s->cap) {
                return -2;
            }
            s->dst[s->out++] = (uint8_t)sym;
        } else if (sym == 256) {
            return 0;
        } else {
            sym -= 257;
            if (sym >= 29) {
                return -3;
            }
            int e = inf_bits(s, k_lext[sym]);
            if (e < 0) {
                return -1;
            }
            uint32_t len = (uint32_t)k_lbase[sym] + (uint32_t)e;
            int ds = inf_decode(s, dc);
            if (ds < 0 || ds >= 30) {
                return -3;
            }
            e = inf_bits(s, k_dext[ds]);
            if (e < 0) {
                return -1;
            }
            uint32_t dist = (uint32_t)k_dbase[ds] + (uint32_t)e;
            if (dist > s->out || len > s->cap - s->out) {
                return -4;
            }
            for (uint32_t i = 0; i < len; i++) {
                s->dst[s->out] = s->dst[s->out - dist];
                s->out++;
            }
        }
    }
}

static int inf_dynamic(Inf* s) {
    static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    int16_t lengths[320];
    Huff lc, dc;
    int nlen = inf_bits(s, 5), ndist = inf_bits(s, 5), ncode = inf_bits(s, 4);
    if (nlen < 0 || ndist < 0 || ncode < 0) {
        return -1;
    }
    nlen += 257;
    ndist += 1;
    ncode += 4;
    if (nlen > 286 || ndist > 30) {
        return -5;
    }
    int idx;
    for (idx = 0; idx < ncode; idx++) {
        int v = inf_bits(s, 3);
        if (v < 0) {
            return -1;
        }
        lengths[order[idx]] = (int16_t)v;
    }
    for (; idx < 19; idx++) {
        lengths[order[idx]] = 0;
    }
    if (inf_construct(&lc, lengths, 19) != 0) {
        return -5;
    }
    idx = 0;
    while (idx < nlen + ndist) {
        int sym = inf_decode(s, &lc);
        if (sym < 0) {
            return -1;
        }
        if (sym < 16) {
            lengths[idx++] = (int16_t)sym;
        } else {
            int len = 0, rep;
            if (sym == 16) {
                if (idx == 0) {
                    return -5;
                }
                len = lengths[idx - 1];
                rep = inf_bits(s, 2);
                rep = rep < 0 ? rep : rep + 3;
            } else if (sym == 17) {
                rep = inf_bits(s, 3);
                rep = rep < 0 ? rep : rep + 3;
            } else {
                rep = inf_bits(s, 7);
                rep = rep < 0 ? rep : rep + 11;
            }
            if (rep < 0) {
                return -1;
            }
            if (idx + rep > nlen + ndist) {
                return -5;
            }
            while (rep--) {
                lengths[idx++] = (int16_t)len;
            }
        }
    }
    if (lengths[256] == 0) {
        return -5;
    }
    int err = inf_construct(&lc, lengths, nlen);
    if (err != 0 && (err < 0 || nlen != lc.count[0] + lc.count[1])) {
        return -5;
    }
    err = inf_construct(&dc, lengths + nlen, ndist);
    if (err != 0 && (err < 0 || ndist != dc.count[0] + dc.count[1])) {
        return -5;
    }
    return inf_codes(s, &lc, &dc);
}

static int inf_fixed(Inf* s) {
    int16_t lengths[288 + 30];
    Huff lc, dc;
    int i = 0;
    for (; i < 144; i++) lengths[i] = 8;
    for (; i < 256; i++) lengths[i] = 9;
    for (; i < 280; i++) lengths[i] = 7;
    for (; i < 288; i++) lengths[i] = 8;
    inf_construct(&lc, lengths, 288);
    for (i = 0; i < 30; i++) lengths[i] = 5;
    inf_construct(&dc, lengths, 30);
    return inf_codes(s, &lc, &dc);
}

/* zlib header, deflate blocks; the Adler-32 at the end is not checked (GCZ has its own per-block hash that
 * nothing here needs). Returns the bytes written or a negative error. */
int32_t discfmt_zlib_inflate(const uint8_t* src, uint32_t n, uint8_t* dst, uint32_t cap) {
    if (n < 3 || (src[0] & 0x0F) != 8 || ((src[0] << 8) | src[1]) % 31 != 0 || (src[1] & 0x20) != 0) {
        return -10;
    }
    Inf s = {src, n, 2, 0, 0, dst, cap, 0};
    int last;
    do {
        last = inf_bits(&s, 1);
        int type = inf_bits(&s, 2);
        if (last < 0 || type < 0) {
            return -11;
        }
        int err;
        if (type == 0) {
            s.bitbuf = 0;
            s.bitcnt = 0;
            if (s.pos + 4 > s.n) {
                return -12;
            }
            uint32_t len = (uint32_t)s.src[s.pos] | (uint32_t)s.src[s.pos + 1] << 8;
            uint32_t nlen = (uint32_t)s.src[s.pos + 2] | (uint32_t)s.src[s.pos + 3] << 8;
            s.pos += 4;
            if (len != (~nlen & 0xFFFFu) || len > s.n - s.pos || len > s.cap - s.out) {
                return -12;
            }
            memcpy(s.dst + s.out, s.src + s.pos, len);
            s.pos += len;
            s.out += len;
            err = 0;
        } else if (type == 1) {
            err = inf_fixed(&s);
        } else if (type == 2) {
            err = inf_dynamic(&s);
        } else {
            return -13;
        }
        if (err != 0) {
            return err < -100 ? err : -20 + err;
        }
    } while (!last);
    return (int32_t)s.out;
}

/* ---- opening ---- */

static void fill_info(DiscfmtInfo* info) {
    for (int i = 0; i < 6; i++) {
        unsigned char c = info->head[i];
        info->id[i] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
    }
    info->id[6] = '\0';
    info->revision = info->head[7];
    info->nkit = memcmp(info->head + 0x200, "NKIT", 4) == 0;
}

void discfmt_close(Discfmt* d) {
    if (d == NULL) {
        return;
    }
    free(d->phys);
    free(d->cbuf);
    free(d->dbuf);
    free(d);
}

static int open_ciso(Discfmt* d, const uint8_t* h, const char** why) {
    uint32_t bs = le32(h + 4);
    if (bs < 0x800u || bs > MAX_BLOCK || (bs & 0x7FFu) != 0) {
        *why = "CISO block size is not valid";
        return -1;
    }
    uint8_t* map = malloc(CISO_MAX_BLOCKS);
    d->phys = malloc(CISO_MAX_BLOCKS * sizeof(uint16_t));
    if (map == NULL || d->phys == NULL) {
        free(map);
        *why = "out of memory";
        return -1;
    }
    if (d->file_size < CISO_HEADER || d->rd(d->ctx, 8, map, CISO_MAX_BLOCKS) != (int32_t)CISO_MAX_BLOCKS) {
        free(map);
        *why = "CISO block map is cut off";
        return -1;
    }
    uint32_t present = 0, last = 0;
    for (uint32_t i = 0; i < CISO_MAX_BLOCKS; i++) {
        if (map[i] != 0) {
            d->phys[i] = (uint16_t)present++;
            last = i + 1;
        } else {
            d->phys[i] = 0xFFFF;
        }
    }
    free(map);
    if (present == 0) {
        *why = "CISO image holds no blocks";
        return -1;
    }
    /* Every block but possibly the last must lie wholly in the file; the last must at least start in it. */
    if (CISO_HEADER + (uint64_t)(present - 1) * bs >= d->file_size) {
        *why = "CISO image is cut short";
        return -1;
    }
    d->block = bs;
    d->nblocks = last;
    d->logical = (uint64_t)last * bs;
    return 0;
}

static int gcz_page(Discfmt* d, uint32_t i) {
    uint32_t base = i - i % GCZ_PAGE;
    if (d->page_cnt != 0 && i >= d->page_base && i < d->page_base + d->page_cnt) {
        return 0;
    }
    uint32_t cnt = d->nblocks - base < GCZ_PAGE + 1 ? d->nblocks - base : GCZ_PAGE + 1;
    uint8_t* raw = d->ptr_raw;
    if (d->rd(d->ctx, GCZ_HEADER + (uint64_t)base * 8, raw, cnt * 8) != (int32_t)(cnt * 8)) {
        d->page_cnt = 0;
        return -1;
    }
    for (uint32_t k = 0; k < cnt; k++) {
        d->ptr_page[k] = le64(raw + k * 8);
    }
    d->page_base = base;
    d->page_cnt = cnt;
    return 0;
}

/* Where block i lies: offset (from the data start), stored size and whether it is stored uncompressed. */
static int gcz_locate(Discfmt* d, uint32_t i, uint64_t* off, uint32_t* csize, int* raw) {
    if (gcz_page(d, i) != 0) {
        return -1;
    }
    uint64_t p = d->ptr_page[i - d->page_base];
    uint64_t end;
    if (i + 1 < d->nblocks) {
        if (gcz_page(d, i + 1) != 0) {
            return -1;
        }
        end = d->ptr_page[i + 1 - d->page_base] & ~GCZ_UNCOMPRESSED;
        if (gcz_page(d, i) != 0) { /* the second lookup may have replaced the page */
            return -1;
        }
    } else {
        end = d->comp_size;
    }
    uint64_t start = p & ~GCZ_UNCOMPRESSED;
    if (start > end || end > d->comp_size || d->data_off + end > d->file_size) {
        return -2;
    }
    if (end - start > d->block + 64u) {
        return -2;
    }
    *off = start;
    *csize = (uint32_t)(end - start);
    *raw = (p & GCZ_UNCOMPRESSED) != 0;
    return 0;
}

static int gcz_load(Discfmt* d, uint32_t i) {
    if (d->dblk == (int64_t)i) {
        return 0;
    }
    d->dblk = -1;
    uint64_t off;
    uint32_t cs;
    int raw;
    if (gcz_locate(d, i, &off, &cs, &raw) != 0) {
        return -1;
    }
    uint64_t dsz64 = d->logical - (uint64_t)i * d->block;
    uint32_t dsz = dsz64 < d->block ? (uint32_t)dsz64 : d->block;
    if (cs == 0 || d->rd(d->ctx, d->data_off + off, d->cbuf, cs) != (int32_t)cs) {
        return -1;
    }
    if (raw) {
        if (cs < dsz) {
            return -1;
        }
        memcpy(d->dbuf, d->cbuf, dsz);
    } else if (discfmt_zlib_inflate(d->cbuf, cs, d->dbuf, dsz) != (int32_t)dsz) {
        return -1;
    }
    d->dblk = (int64_t)i;
    return 0;
}

static int open_gcz(Discfmt* d, const uint8_t* h, const char** why) {
    uint64_t comp = le64(h + 8), data = le64(h + 16);
    uint32_t bs = le32(h + 24), nb = le32(h + 28);
    if (bs < 0x800u || bs > GCZ_MAX_BLOCK || nb == 0 || nb > GCZ_MAX_BLOCKS) {
        *why = "GCZ header is not valid";
        return -1;
    }
    if (data == 0 || data > ((uint64_t)nb * bs) || data + bs <= (uint64_t)nb * bs) {
        *why = "GCZ block count does not match its size";
        return -1;
    }
    uint64_t data_off = GCZ_HEADER + (uint64_t)nb * 12;
    if (data_off > d->file_size || comp > d->file_size - data_off) {
        *why = "GCZ image is cut short";
        return -1;
    }
    d->block = bs;
    d->nblocks = nb;
    d->comp_size = comp;
    d->data_off = data_off;
    d->logical = data;
    d->dblk = -1;
    d->cbuf = malloc(bs + 64u);
    d->dbuf = malloc(bs);
    if (d->cbuf == NULL || d->dbuf == NULL) {
        *why = "out of memory";
        return -1;
    }
    return 0;
}

Discfmt* discfmt_open(DiscfmtRead rd, void* ctx, uint64_t file_size, DiscfmtInfo* info, const char** why) {
    static const char* none;
    if (why == NULL) {
        why = &none;
    }
    *why = "";
    memset(info, 0, sizeof(*info));
    info->kind = DISCFMT_UNKNOWN;
    strcpy(info->id, "??????");
    if (file_size < DISCFMT_HEAD) {
        *why = "file is shorter than a disc header";
        return NULL;
    }
    uint8_t first[32];
    if (rd(ctx, 0, first, sizeof(first)) != (int32_t)sizeof(first)) {
        *why = "cannot read the file";
        return NULL;
    }
    Discfmt* d = calloc(1, sizeof(*d));
    if (d == NULL) {
        *why = "out of memory";
        return NULL;
    }
    d->rd = rd;
    d->ctx = ctx;
    d->file_size = file_size;
    d->dblk = -1;
    int rc;
    if (memcmp(first, "CISO", 4) == 0) {
        d->kind = DISCFMT_CISO;
        rc = open_ciso(d, first, why);
    } else if (le32(first) == 0xB10BC001u) {
        d->kind = DISCFMT_GCZ;
        rc = open_gcz(d, first, why);
    } else if (memcmp(first, "RVZ\x01", 4) == 0 || memcmp(first, "WIA\x01", 4) == 0) {
        info->kind = first[0] == 'R' ? DISCFMT_RVZ : DISCFMT_WIA;
        *why = "unsupported format";
        discfmt_close(d);
        return NULL;
    } else {
        d->kind = DISCFMT_ISO;
        d->logical = file_size;
        rc = 0;
    }
    info->kind = d->kind;
    if (rc != 0) {
        discfmt_close(d);
        return NULL;
    }
    info->logical_size = d->logical;
    if (discfmt_read(d, 0, info->head, DISCFMT_HEAD) != (int32_t)DISCFMT_HEAD) {
        *why = d->kind == DISCFMT_ISO ? "cannot read the header" : "first block is damaged";
        discfmt_close(d);
        return NULL;
    }
    fill_info(info);
    if (be32(info->head + 0x18) == WII_MAGIC) {
        *why = "Wii disc, not GameCube";
        discfmt_close(d);
        return NULL;
    }
    if (be32(info->head + 0x1C) != GC_MAGIC) {
        *why = "not a GameCube disc (no disc magic)";
        discfmt_close(d);
        return NULL;
    }
    return d;
}

int32_t discfmt_read(Discfmt* d, uint64_t off, void* buf, uint32_t n) {
    uint8_t* out = buf;
    if (d == NULL) {
        return -1;
    }
    if (off >= d->logical) {
        return 0;
    }
    if (n > d->logical - off) {
        n = (uint32_t)(d->logical - off);
    }
    if (d->kind == DISCFMT_ISO) {
        return d->rd(d->ctx, off, buf, n);
    }
    uint32_t done = 0;
    while (done < n) {
        uint64_t pos = off + done;
        uint32_t blk = (uint32_t)(pos / d->block);
        uint32_t in = (uint32_t)(pos % d->block);
        uint32_t take = d->block - in < n - done ? d->block - in : n - done;
        if (d->kind == DISCFMT_CISO) {
            if (blk >= d->nblocks) {
                break;
            }
            if (d->phys[blk] == 0xFFFF) {
                memset(out + done, 0, take);
            } else {
                uint64_t at = CISO_HEADER + (uint64_t)d->phys[blk] * d->block + in;
                int32_t got = d->rd(d->ctx, at, out + done, take);
                if (got < 0) {
                    return got;
                }
                if ((uint32_t)got != take) {
                    return -3; /* the file ends inside a block the map says is there */
                }
            }
        } else {
            if (blk >= d->nblocks || gcz_load(d, blk) != 0) {
                return -4;
            }
            memcpy(out + done, d->dbuf + in, take);
        }
        done += take;
    }
    return (int32_t)done;
}

/* ---- the pick ---- */

static int ieq(const char* a, const char* b) {
    for (; *a != '\0' && *b != '\0'; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) {
            return 0;
        }
    }
    return *a == *b;
}

int discfmt_pick(DiscCand* c, int n, const char* want_id, int want_rev, const char* prefer, int* near,
                 const char** how) {
    int best = -1, pref = -1, eligible = 0;
    if (near != NULL) {
        *near = -1;
    }
    for (int i = 0; i < n; i++) {
        c[i].chosen = 0;
        if (c[i].reject[0] != '\0') {
            continue; /* the open failed; the reason is already set */
        }
        int id_ok = want_id != NULL ? memcmp(c[i].id, want_id, 6) == 0
                                    : (memcmp(c[i].id, "G8M", 3) == 0 && memcmp(c[i].id + 4, "01", 2) == 0);
        if (!id_ok) {
            snprintf(c[i].reject, sizeof(c[i].reject), "game ID %s, this build needs %s", c[i].id,
                     want_id != NULL ? want_id : "G8M?01");
        } else if (c[i].revision != want_rev) {
            snprintf(c[i].reject, sizeof(c[i].reject), "%s revision %d, this build needs revision %d", c[i].id,
                     c[i].revision, want_rev);
        } else {
            eligible++;
            if (prefer != NULL && prefer[0] != '\0' && ieq(c[i].name, prefer)) {
                pref = i;
            }
            if (best < 0 || c[i].mtime > c[best].mtime || (c[i].mtime == c[best].mtime && strcmp(c[i].name, c[best].name) < 0)) {
                best = i;
            }
            continue;
        }
        if (near != NULL && *near < 0) {
            *near = i;
        }
    }
    if (pref >= 0) {
        best = pref;
    }
    if (best < 0) {
        return -1;
    }
    if (how != NULL) {
        *how = pref >= 0 ? "named in disc.txt" : (eligible == 1 ? "only match" : "newest");
    }
    for (int i = 0; i < n; i++) {
        if (i == best) {
            c[i].chosen = 1;
        } else if (c[i].reject[0] == '\0') {
            snprintf(c[i].reject, sizeof(c[i].reject), pref >= 0 ? "another matching image is named in disc.txt"
                                                                  : "matches too, but an image with a newer time was chosen");
        }
    }
    return best;
}
