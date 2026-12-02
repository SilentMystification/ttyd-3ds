/* GPU command list dumps (debug aid, no effect on rendering).
 *
 * The render thread calls plat_gpudump_record() for every record just before C3D_FrameEnd: the raw u32
 * words that citro3d/GPUCMD wrote for that record (the command buffer is one buffer, so only the latest
 * list is still in memory) and the address ranges of the vertex and index arenas the record draws from
 * are remembered. Two users:
 *   - gpu_fence_wait (plat/gpu.c), on the first 2 s timeout: plat_gpudump_hang() writes the list of the
 *     record the GPU has not finished (done seq + 1) to sdmc:/3ds/ttyd/gpuhang/. The render thread is
 *     then still inside C3D_FrameBegin waiting for the GPU, so the command buffer still holds that list.
 *   - switch gpudump=N (Azahar or console): every record of game frame N is written the same way, so the
 *     same frame can be compared with tools/port3ds/gpu_cmd_diff.py.
 * Files, in sdmc:/3ds/ttyd/gpuhang/: <tag>_f<frame>_r<seq>.bin (the raw words, little-endian) and
 * <tag>_f<frame>_r<seq>.txt (key=value lines: seq, frame, words, command buffer address, vertex and index
 * arena ranges, linear heap and VRAM ranges, the render phase). tag is "hang" or "dump_sp" / "dump_d" (path; switch gpudumptag=NAME appends _NAME).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <3ds.h>

#include "plat_internal.h"

#define ACC_MAX 64u
typedef struct {
    const u32* a;
    u32 w; /* words */
} AccList;

typedef struct {
    u32 seq, frame, part; /* part: 0 for the first list of a record, then 1, 2 (a copy pass that needed a new frame) */
    const u32* addr;
    u32 words;
    uintptr_t verts, idx;
    u32 vert_bytes, idx_bytes;
    int valid;
    u32 nacc;           /* the lists GX_ProcessCommandList was given since the C3D frame began (chunk runs, citro3d splits), in order */
    AccList acc[ACC_MAX];
    int native; /* a native frame (gxsubmit): its lists are exactly acc, in queue order; the head is only the block buffer */
} ListNote;

static ListNote s_last;
const u32* plat_gpudump_frame_base; /* switch gpuhangloc: the frame's first list word; the dumps then hold the whole frame, not the list since the last split */
static int s_target_frame = -1; /* switch gpudump=N */
static int s_hang_done;
static int s_test_hang = -1; /* switch gpuhangtest=N: the render thread stops before C3D_FrameBegin of game frame N */

extern u32 __ctru_linear_heap, __ctru_linear_heap_size;

/* ---- the memory the list reads (<stem>.mem) ----
 * gpu_cmd_diff.py checks index ranges, attribute buffer extents and textures offline, so it needs the bytes the
 * GPU reads. The list is walked here with a small register tracker (attribute buffer base/offsets, index buffer,
 * texture units) and, at each draw trigger, the buffers the draw addresses are added to a region table: the vertex
 * and index arenas of the record, every attribute buffer base (from its start to the highest vertex a draw
 * fetches; alloc is the allocation size when linearGetSize knows it) and the first MEM_TEXSAMPLE bytes of each enabled texture. File layout, all
 * little-endian u32: "MEM1", n, then n entries {phys, virt, len, alloc, kind} (kind 0 vertex arena, 1 index arena,
 * 2 attribute buffer, 3 texture sample; alloc is 0 when unknown), then the n data blocks in order. */
#define MEM_MAX_REGIONS 1024
#define MEM_CAP (16u << 20)
#define MEM_TEXSAMPLE 64u
typedef struct {
    u32 phys, virt, len, alloc, kind;
} DumpRegion;
static DumpRegion s_reg[MEM_MAX_REGIONS];
static u32 s_nreg, s_mem_total;

static int lin_ok(u32 virt) { return virt >= __ctru_linear_heap && virt < __ctru_linear_heap + __ctru_linear_heap_size; }

/* The linear heap is one contiguous physical block: virtual = heap + (phys - heap's physical start). 0 outside it. */
static u32 phys_to_virt(u32 phys) {
    u32 p0 = (u32)osConvertVirtToPhys((void*)(uintptr_t)__ctru_linear_heap);
    return phys >= p0 && phys - p0 < __ctru_linear_heap_size ? __ctru_linear_heap + (phys - p0) : 0;
}

/* Adds (or widens) the region starting at virt. */
static void mem_add(u32 virt, u32 len, u32 alloc, u32 kind) {
    if (!lin_ok(virt) || len == 0) {
        return;
    }
    u32 room = __ctru_linear_heap + __ctru_linear_heap_size - virt;
    if (len > room) {
        len = room;
    }
    for (u32 i = 0; i < s_nreg; i++) {
        if (s_reg[i].virt == virt) {
            if (len > s_reg[i].len && s_mem_total + (len - s_reg[i].len) <= MEM_CAP) {
                s_mem_total += len - s_reg[i].len;
                s_reg[i].len = len;
            }
            return;
        }
    }
    if (s_nreg == MEM_MAX_REGIONS || s_mem_total + len > MEM_CAP) {
        return;
    }
    s_reg[s_nreg++] = (DumpRegion){(u32)osConvertVirtToPhys((void*)(uintptr_t)virt), virt, len, alloc, kind};
    s_mem_total += len;
}

/* The memory a draw reads from the buffer at phys: bytes from there on, at least need. The region covers what the
 * draw addresses (one stride past the highest vertex), so a vertex fetch past the end of the allocation is still
 * dumped; alloc (linearGetSize, 0 when the pointer is not an allocation start) says where the buffer really ends. */
static void mem_add_buffer(u32 phys, u32 need) {
    u32 virt = phys_to_virt(phys);
    if (!lin_ok(virt) || need == 0) {
        return;
    }
    for (u32 i = 0; i < s_nreg; i++) {
        if (s_reg[i].virt == virt) {
            mem_add(virt, need, s_reg[i].alloc, s_reg[i].kind); /* widen */
            return;
        }
        if (s_reg[i].kind <= 1 && virt > s_reg[i].virt && virt - s_reg[i].virt < s_reg[i].len) {
            return; /* inside an arena (the indices of a draw): already dumped with it */
        }
    }
    u32 alloc = (u32)linearGetSize((void*)(uintptr_t)virt);
    if (alloc == 0 || alloc > __ctru_linear_heap_size || !lin_ok(virt + alloc - 1)) {
        alloc = 0;
    }
    mem_add(virt, need, alloc, 2);
}

/* Register tracker over the list (same framing as gpu_cmd_diff.py's decode). */
static u32 s_st[0x300]; /* the tracker's registers: kept across the pieces of one dump (the GPU keeps them across lists) */
static void mem_walk(const u32* w, u32 n) {
    u32* st = s_st;
    for (u32 i = 0; i + 1 < n;) {
        u32 p0 = w[i], hdr = w[i + 1];
        u32 reg = hdr & 0xFFFF, mask = (hdr >> 16) & 0xF, extra = (hdr >> 20) & 0xFF, consec = hdr >> 31;
        if (i + 2 + extra > n) {
            break;
        }
        for (u32 k = 0; k <= extra; k++) {
            u32 r = reg + (consec ? k : 0);
            u32 v = k == 0 ? p0 : w[i + 1 + k];
            if (r >= 0x300 || mask == 0) {
                continue;
            }
            u32 keep = 0;
            for (u32 b = 0; b < 4; b++) {
                if (!(mask >> b & 1)) {
                    keep |= 0xFFu << (8 * b);
                }
            }
            st[r] = (st[r] & keep) | (v & ~keep);
            if (r == 0x22E || r == 0x22F) {
                /* a draw trigger: the span of vertices it fetches from each attribute buffer */
                u32 base = st[0x200] << 3, nv = st[0x228], first = st[0x22A], hi = first + nv; /* vertices [first, hi) */
                if (r == 0x22F) {
                    u32 ib = phys_to_virt(base + (st[0x227] & 0x0FFFFFFF)), u16fmt = st[0x227] >> 31;
                    u32 isz = u16fmt ? 2 : 1, mx = 0, seen = 0;
                    if (lin_ok(ib) && lin_ok(ib + nv * isz - 1)) {
                        for (u32 j = 0; j < nv; j++) {
                            u32 x = u16fmt ? ((const u16*)(uintptr_t)ib)[j] : ((const u8*)(uintptr_t)ib)[j];
                            mx = x > mx ? x : mx;
                            seen = 1;
                        }
                        mem_add_buffer(base + (st[0x227] & 0x0FFFFFFF), nv * isz);
                    }
                    hi = seen ? first + mx + 1 : first;
                }
                for (u32 b = 0; b < 12; b++) {
                    u32 c2 = st[0x205 + 3 * b];
                    if ((c2 >> 28) != 0) {
                        mem_add_buffer(base + st[0x203 + 3 * b], hi * ((c2 >> 16) & 0xFF) + 16);
                    }
                }
                static const u16 ar[3] = {0x85, 0x95, 0x9D};
                for (u32 u = 0; u < 3; u++) {
                    if ((st[0x80] >> u & 1) && st[ar[u]] != 0) {
                        mem_add(phys_to_virt(st[ar[u]] << 3), MEM_TEXSAMPLE, 0, 3);
                    }
                }
            }
        }
        i += 2 + extra + ((extra + 2) & 1);
    }
}

/* ---- every list the GPU runs for a record, in execution order ----
 * Under K (gxone=1 gxchunk=1) the head list citro3d holds is only a part: the draws are in the chunk runs submitted
 * as command lists of their own (GX_ProcessCommandList, seen by the wrap below) and, with gxcall, in chunks a list
 * calls (CMDBUF_SIZE1/ADDR1, then CMDBUF_JUMP1; the chunk's JUMP0 returns to the word after the call, so a call is
 * the chunk's words spliced in after the call's command). flat_list walks one list and hands its pieces, called chunks
 * spliced in, to fn in that order (calls bounded in depth and in total words, so a cycle ends). */
#define FLAT_DEPTH 4u
#define FLAT_CAP_WORDS (2u << 20)
typedef void (*FlatFn)(const u32* w, u32 n, u32 depth, void* ctx);
static u32 s_flat_words;

static void flat_list(const u32* w, u32 n, u32 depth, FlatFn fn, void* ctx) {
    u32 sz1 = 0, ad1 = 0, start = 0;
    for (u32 i = 0; i + 1 < n;) {
        u32 hdr = w[i + 1];
        u32 reg = hdr & 0xFFFF, mask = (hdr >> 16) & 0xF, extra = (hdr >> 20) & 0xFF, consec = hdr >> 31;
        if (i + 2 + extra > n) {
            break;
        }
        u32 end = i + 2 + extra + ((extra + 2) & 1);
        int call = 0;
        for (u32 k = 0; k <= extra && mask != 0; k++) {
            u32 r = reg + (consec ? k : 0), v = k == 0 ? w[i] : w[i + 1 + k];
            if (r == 0x239) {
                sz1 = v;
            } else if (r == 0x23B) {
                ad1 = v;
            } else if (r == 0x23D) {
                call = 1;
            }
        }
        if (call && end <= n) {
            fn(w + start, end - start, depth, ctx);
            start = end;
            u32 virt = phys_to_virt(ad1 << 3), words = sz1 << 1; /* SIZE is bytes / 8 */
            if (depth < FLAT_DEPTH && words != 0 && lin_ok(virt) && lin_ok(virt + words * 4 - 1) &&
                s_flat_words + words <= FLAT_CAP_WORDS) {
                s_flat_words += words;
                flat_list((const u32*)(uintptr_t)virt, words, depth + 1, fn, ctx);
            }
        }
        i = end;
    }
    if (n > start) {
        fn(w + start, n - start, depth, ctx);
    }
}

/* The lists of a record in order: citro3d's earlier lists and the chunk runs (acc), then the head list. */
static u32 note_lists(const ListNote* n, AccList* out, u32 max) {
    u32 c = 0;
    if (n->native && n->nacc != 0) {
        for (; c < n->nacc && c < max; c++) {
            out[c] = n->acc[c];
        }
        return c;
    }
    const u32* hb = n->addr;
    const u32* he = n->addr + n->words;
    for (u32 i = 0; i < n->nacc && c < max; i++) {
        if (n->acc[i].a >= hb && n->acc[i].a < he) {
            continue; /* inside the head list (gpuhangloc's frame base holds the whole frame) */
        }
        out[c++] = n->acc[i];
    }
    if (c < max && n->addr != NULL) {
        out[c++] = (AccList){n->addr, n->words};
    }
    return c;
}

static void walk_fn(const u32* w, u32 n, u32 depth, void* ctx) {
    (void)depth;
    (void)ctx;
    mem_walk(w, n);
}

typedef struct {
    FILE* f;
    u32 off, pieces, list;
    char* idx;
    u32 idx_len, idx_cap;
} OutCtx;

static void out_fn(const u32* w, u32 n, u32 depth, void* vctx) {
    OutCtx* c = (OutCtx*)vctx;
    if (c->f != NULL) {
        fwrite(w, 4, n, c->f);
    }
    if (c->idx != NULL && c->idx_len + 96 < c->idx_cap) {
        c->idx_len += (u32)snprintf(c->idx + c->idx_len, c->idx_cap - c->idx_len,
                                    "piece%lu=list %lu depth %lu word %lu words %lu at %08lx\n", (unsigned long)c->pieces,
                                    (unsigned long)c->list, (unsigned long)depth, (unsigned long)c->off, (unsigned long)n,
                                    (unsigned long)(uintptr_t)w);
    }
    c->pieces++;
    c->off += n;
}

/* Writes the .bin of the record (every list, flat) and returns its words; idx gets the index lines for the .txt. */
static u32 write_bin(const char* path, const ListNote* n, char* idx, u32 idx_cap, u32* lists_out) {
    AccList ls[ACC_MAX + 1];
    u32 nl = note_lists(n, ls, ACC_MAX + 1);
    OutCtx c = {fopen(path, "wb"), 0, 0, 0, idx, 0, idx_cap};
    s_flat_words = 0;
    for (u32 i = 0; i < nl; i++) {
        c.list = i;
        flat_list(ls[i].a, ls[i].w, 0, out_fn, &c);
    }
    if (c.f != NULL) {
        fclose(c.f);
    }
    *lists_out = nl;
    idx[c.idx_len < idx_cap ? c.idx_len : idx_cap - 1] = 0;
    return c.off;
}

static void write_mem(const char* stem, const ListNote* n) {
    s_nreg = 0;
    s_mem_total = 0;
    mem_add((u32)(uintptr_t)n->verts, n->vert_bytes, n->vert_bytes, 0);
    mem_add((u32)(uintptr_t)n->idx, n->idx_bytes, n->idx_bytes, 1);
    memset(s_st, 0, sizeof(s_st));
    AccList ls[ACC_MAX + 1];
    u32 nl = note_lists(n, ls, ACC_MAX + 1);
    s_flat_words = 0;
    for (u32 i = 0; i < nl; i++) {
        flat_list(ls[i].a, ls[i].w, 0, walk_fn, NULL);
    }
    char path[64];
    snprintf(path, sizeof(path), "gpuhang/%s.mem", stem);
    FILE* f = fopen(path, "wb");
    if (f == NULL) {
        return;
    }
    u32 head[2] = {0x314D454Du /* "MEM1" */, s_nreg};
    fwrite(head, 4, 2, f);
    fwrite(s_reg, sizeof(DumpRegion), s_nreg, f);
    for (u32 i = 0; i < s_nreg; i++) {
        fwrite((const void*)(uintptr_t)s_reg[i].virt, 1, s_reg[i].len, f);
    }
    fclose(f);
    PLOG_I("gpudump: %lu memory regions, %lu bytes -> gpuhang/%s.mem", (unsigned long)s_nreg, (unsigned long)s_mem_total, stem);
}

/* Bisect aid (switches gpudrawcut=K, gpudrawskip=A-B, gpudrawrec=S): render_record asks before every game draw call
 * (C3D_DrawArrays / C3D_DrawElements) whether to make it. idx counts those calls in the record from 0, in the order
 * of the draw triggers in the dumped list (tools/port3ds/gpu_cmd_diff.py prints the same number). The filter applies
 * to the records of game frame gpudump=N when gpudump is given, else to every record; gpudrawrec=S narrows it to the
 * record with submit number S. cut: only draws 0..K-1 are made. skip: draws A..B (inclusive) are not made. */
static int s_cut = -1, s_skip_a = -1, s_skip_b = -1, s_rec_only = -1;
int plat_gpudump_filter_on; /* gpu.c tests it inline before each draw: no call while no filter is set */
#define s_filter plat_gpudump_filter_on

int plat_gpudump_draw_filter_fn(u32 frame, u32 seq, u32 idx) {
    if (!s_filter || (s_target_frame >= 0 && (int)frame != s_target_frame) || (s_rec_only >= 0 && (int)seq != s_rec_only)) {
        return 1;
    }
    if (s_cut >= 0 && (int)idx >= s_cut) {
        return 0;
    }
    return !(s_skip_a >= 0 && (int)idx >= s_skip_a && (int)idx <= s_skip_b);
}

void plat_gpudump_init(void) {
    s_target_frame = plat_switch_int("gpudump", -1);
    s_test_hang = plat_switch_int("gpuhangtest", -1);
    s_cut = plat_switch_int("gpudrawcut", -1);
    s_rec_only = plat_switch_int("gpudrawrec", -1);
    char v[24];
    if (plat_switch_value("gpudrawskip", v, sizeof(v))) {
        char* end;
        long a = strtol(v, &end, 0);
        long b = *end == '-' ? strtol(end + 1, NULL, 0) : a;
        if (end != v && b >= a) {
            s_skip_a = (int)a;
            s_skip_b = (int)b;
        }
    }
    s_filter = s_cut >= 0 || s_skip_a >= 0;
    if (s_filter) {
        PLOG_W("gpudrawcut/gpudrawskip: draws are dropped (cut %d, skip %d-%d, %s)", s_cut, s_skip_a, s_skip_b,
               s_target_frame >= 0 ? "game frame of gpudump only" : "every frame");
    }
    if (s_target_frame >= 0) {
        PLOG_I("gpudump: command lists of game frame %d go to gpuhang/dump_%s_f%d_r*", s_target_frame,
                plat_path_sp() ? "sp" : "d", s_target_frame);
    }
}

/* ---- the GX call ring ----
 * citro3d's queue also holds display transfers, texture copies and memory fills, and the list dumps show only the
 * command list. --wrap of GX_ProcessCommandList, GX_DisplayTransfer, GX_TextureCopy and GX_MemoryFill (CMakeLists.txt)
 * keeps the last 32 calls of every thread: kind, arguments, tick and the latest submitted record number. The write
 * index is an atomic counter (calls come from the render and the game thread); a slot is valid when its stamp is the
 * call number + 1, written last, so the hang dump skips a slot another thread is still writing. */
#define GXR_N 32
enum { GXK_LIST, GXK_DISPLAY, GXK_TEXCOPY, GXK_FILL };
typedef struct {
    volatile u32 stamp; /* call number + 1; 0 = never written */
    u32 kind, rec;
    u64 tick;
    u32 a[8];
} GxCall;
static GxCall s_gxr[GXR_N];
static u32 s_gxr_n;
uint32_t plat_gpu_submit_seq(void);

static void gxr_put(u32 kind, const u32* a, u32 na) {
    u32 n = __atomic_fetch_add(&s_gxr_n, 1, __ATOMIC_RELAXED);
    GxCall* c = &s_gxr[n % GXR_N];
    __atomic_store_n(&c->stamp, 0, __ATOMIC_RELEASE);
    c->kind = kind;
    c->rec = plat_gpu_submit_seq();
    c->tick = svcGetSystemTick();
    memset(c->a, 0, sizeof(c->a));
    for (u32 i = 0; i < na; i++) {
        c->a[i] = a[i];
    }
    __atomic_store_n(&c->stamp, n + 1, __ATOMIC_RELEASE);
}

Result __real_GX_ProcessCommandList(u32* buf0a, u32 buf0s, u8 flags);
Result __real_GX_DisplayTransfer(u32* inadr, u32 indim, u32* outadr, u32 outdim, u32 flags);
Result __real_GX_TextureCopy(u32* inadr, u32 indim, u32* outadr, u32 outdim, u32 size, u32 flags);
Result __real_GX_MemoryFill(u32* buf0a, u32 buf0v, u32* buf0e, u16 control0, u32* buf1a, u32 buf1v, u32* buf1e,
                            u16 control1);

/* switch gxsubmit=2 (gpu.c): sees every command list queued, in order (the old path's word stream for the compare) */
void (*plat_gpudump_list_hook)(const u32* w, u32 bytes);

/* The lists of the C3D frame so far (plat_gpudump_record takes them into its note and starts again). The head list
 * C3D_FrameEnd submits right after the record call is not kept: s_acc_drop is its address. */
static AccList s_acc[ACC_MAX];
static u32 s_acc_n;
static const u32* s_acc_drop;

static void gxr_dump(FILE* f);

/* Guard (always on): every address a GX call gives the GPU must map to physical memory (linear heap or VRAM).
 * An address that does not (null, a stale or garbage pointer) makes the GPU/DMA write or read outside the buffer; on
 * the console that can corrupt kernel memory, and the kernel then stops the core (build 1106, ablate=cb_shadow:
 * prefetch abort at 08000000 on core 2, no crash.txt). A bad call is dropped, written at once to gxfault.txt with the
 * ring of the last calls, and the game goes on. */
static u32 s_gx_faults;
static int gx_addr_bad(const void* p) { return p == NULL || osConvertVirtToPhys(p) == 0; }
static int gx_fault(const char* what, const u32* a, u32 na) {
    u32 n = __atomic_fetch_add(&s_gx_faults, 1, __ATOMIC_RELAXED);
    if (n < 8) {
        FILE* f = fopen("gxfault.txt", "a");
        if (f != NULL) {
            fprintf(f, "gx fault %u: %s dropped, rec=%lu args:", (unsigned)n, what, (unsigned long)plat_gpu_submit_seq());
            for (u32 i = 0; i < na; i++) {
                fprintf(f, " %08lx", (unsigned long)a[i]);
            }
            fputc('\n', f);
            gxr_dump(f);
            fflush(f);
            fsync(fileno(f));
            fclose(f);
        }
        PLOG_E("gx fault %u: %s dropped (address not in GPU-visible memory), see gxfault.txt", (unsigned)n, what);
    }
    return 0;
}

Result __wrap_GX_ProcessCommandList(u32* buf0a, u32 buf0s, u8 flags) {
    u32 a[3] = {(u32)(uintptr_t)buf0a, buf0s, flags};
    gxr_put(GXK_LIST, a, 3);
    if (gx_addr_bad(buf0a) || buf0s == 0) {
        gx_fault("ProcessCommandList", a, 3);
        return 0;
    }
    if (plat_gpudump_list_hook != NULL) {
        plat_gpudump_list_hook(buf0a, buf0s);
    }
    const u32* drop = s_acc_drop;
    s_acc_drop = NULL;
    if (drop != buf0a) {
        u32 i = __atomic_fetch_add(&s_acc_n, 1, __ATOMIC_RELAXED);
        if (i < ACC_MAX) {
            s_acc[i] = (AccList){buf0a, buf0s >> 2};
        }
    }
    return __real_GX_ProcessCommandList(buf0a, buf0s, flags);
}
Result __wrap_GX_DisplayTransfer(u32* inadr, u32 indim, u32* outadr, u32 outdim, u32 flags) {
    u32 a[5] = {(u32)(uintptr_t)inadr, indim, (u32)(uintptr_t)outadr, outdim, flags};
    gxr_put(GXK_DISPLAY, a, 5);
    if (gx_addr_bad(inadr) || gx_addr_bad(outadr)) {
        gx_fault("DisplayTransfer", a, 5);
        return 0;
    }
    return __real_GX_DisplayTransfer(inadr, indim, outadr, outdim, flags);
}
Result __wrap_GX_TextureCopy(u32* inadr, u32 indim, u32* outadr, u32 outdim, u32 size, u32 flags) {
    u32 a[6] = {(u32)(uintptr_t)inadr, indim, (u32)(uintptr_t)outadr, outdim, size, flags};
    gxr_put(GXK_TEXCOPY, a, 6);
    if (gx_addr_bad(inadr) || gx_addr_bad(outadr)) {
        gx_fault("TextureCopy", a, 6);
        return 0;
    }
    return __real_GX_TextureCopy(inadr, indim, outadr, outdim, size, flags);
}
Result __wrap_GX_MemoryFill(u32* buf0a, u32 buf0v, u32* buf0e, u16 control0, u32* buf1a, u32 buf1v, u32* buf1e,
                            u16 control1) {
    u32 a[8] = {(u32)(uintptr_t)buf0a, buf0v, (u32)(uintptr_t)buf0e, control0,
                (u32)(uintptr_t)buf1a, buf1v, (u32)(uintptr_t)buf1e, control1};
    gxr_put(GXK_FILL, a, 8);
    if (gx_addr_bad(buf0a) || gx_addr_bad(buf0e) || (buf1a != NULL && (gx_addr_bad(buf1a) || gx_addr_bad(buf1e)))) {
        gx_fault("MemoryFill", a, 8);
        return 0;
    }
    return __real_GX_MemoryFill(buf0a, buf0v, buf0e, control0, buf1a, buf1v, buf1e, control1);
}

/* The ring to the hang .txt, oldest call first: "gx<n> t=<ms>.<us> rec=<submit seq> <kind> <args>". t is the
 * system tick in ms: compare calls with each other. */
static void gxr_dump(FILE* f) {
    u32 end = __atomic_load_n(&s_gxr_n, __ATOMIC_ACQUIRE);
    u32 first = end > GXR_N ? end - GXR_N : 0;
    static const char* const names[] = {"ProcessCommandList buf,size,flags", "DisplayTransfer in,indim,out,outdim,flags",
                                        "TextureCopy in,indim,out,outdim,size,flags",
                                        "MemoryFill buf0,val0,end0,ctl0,buf1,val1,end1,ctl1"};
    static const u32 nargs[] = {3, 5, 6, 8};
    fprintf(f, "gxring_calls=%lu\n", (unsigned long)end);
    for (u32 n = first; n < end; n++) {
        GxCall c = s_gxr[n % GXR_N];
        if (c.stamp != n + 1 || c.kind > GXK_FILL) {
            fprintf(f, "gx%lu (being written or overwritten)\n", (unsigned long)n);
            continue;
        }
        u64 us = c.tick / (SYSCLOCK_ARM11 / 1000000u);
        fprintf(f, "gx%lu t=%lu.%03lu ms rec=%lu %s:", (unsigned long)n, (unsigned long)(us / 1000),
                (unsigned long)(us % 1000), (unsigned long)c.rec, names[c.kind]);
        for (u32 i = 0; i < nargs[c.kind]; i++) {
            fprintf(f, " %08lx", (unsigned long)c.a[i]);
        }
        fputc('\n', f);
    }
}

static void write_files(const char* tag, const ListNote* n, const char* extra) {
    mkdir("gpuhang", 0777);
    char path[64], stem[48];
    if (n->part) {
        snprintf(stem, sizeof(stem), "%s_f%lu_r%lu_p%lu", tag, (unsigned long)n->frame, (unsigned long)n->seq, (unsigned long)n->part);
    } else {
        snprintf(stem, sizeof(stem), "%s_f%lu_r%lu", tag, (unsigned long)n->frame, (unsigned long)n->seq);
    }
    snprintf(path, sizeof(path), "gpuhang/%s.bin", stem);
    static char idx[6144];
    u32 nlists = 0, binwords = write_bin(path, n, idx, sizeof(idx), &nlists);
    write_mem(stem, n);
    FILE* f;
    snprintf(path, sizeof(path), "gpuhang/%s.txt", stem);
    f = fopen(path, "w");
    if (f != NULL) {
        fprintf(f, "seq=%lu\npart=%lu\nframe=%lu\nwords=%lu\ncmdbuf=%08lx\n", (unsigned long)n->seq, (unsigned long)n->part,
                (unsigned long)n->frame, (unsigned long)n->words, (unsigned long)(uintptr_t)n->addr);
        fprintf(f, "verts=%08lx-%08lx\nidx=%08lx-%08lx\n", (unsigned long)n->verts,
                (unsigned long)(n->verts + n->vert_bytes), (unsigned long)n->idx, (unsigned long)(n->idx + n->idx_bytes));
        fprintf(f, "linear=%08lx-%08lx\nvram=18000000-18600000\n", (unsigned long)__ctru_linear_heap,
                (unsigned long)(__ctru_linear_heap + __ctru_linear_heap_size));
        /* the GPU sees physical addresses: the linear heap starts at physical 20000000 (FCRAM) */
        fprintf(f, "verts_phys=%08lx\nidx_phys=%08lx\nlinear_phys=%08lx\n", (unsigned long)osConvertVirtToPhys((void*)n->verts),
                (unsigned long)osConvertVirtToPhys((void*)n->idx), (unsigned long)osConvertVirtToPhys((void*)__ctru_linear_heap));
        /* the .bin holds every list of the record flat, in the order the GPU runs them: lists = those handed to
         * GX_ProcessCommandList plus the head, binwords = the .bin's words (words= is the head list only); each
         * piece line says where a list (or a chunk it calls) starts in the .bin */
        fprintf(f, "lists=%lu\nbinwords=%lu\n%s", (unsigned long)nlists, (unsigned long)binwords, idx);
        if (extra != NULL) {
            fprintf(f, "%s\n", extra);
        }
        if (strcmp(tag, "hang") == 0) {
            gxr_dump(f);
        }
        fclose(f);
    }
    PLOG_I("gpudump: %s record %lu (game frame %lu): %lu words at %08lx, vertex arena %08lx+%lu, index arena %08lx+%lu "
           "-> gpuhang/%s.bin", tag, (unsigned long)n->seq, (unsigned long)n->frame, (unsigned long)n->words,
           (unsigned long)(uintptr_t)n->addr, (unsigned long)n->verts, (unsigned long)n->vert_bytes,
           (unsigned long)n->idx, (unsigned long)n->idx_bytes, stem);
}

void plat_gpudump_record_list(u32 seq, u32 frame, const u32* addr, u32 words, const void* verts, u32 vert_bytes,
                              const void* idx, u32 idx_bytes);
static void dump_note(u32 seq, u32 frame, const u32* addr, u32 words, const void* verts, u32 vert_bytes, const void* idx,
                      u32 idx_bytes, int native);

/* Render thread, right before C3D_FrameEnd of the record. */
void plat_gpudump_record(u32 seq, u32 frame, const void* verts, u32 vert_bytes, const void* idx, u32 idx_bytes) {
    u32* addr = NULL;
    u32 size = 0, off = 0;
    GPUCMD_GetBuffer(&addr, &size, &off);
    if (plat_gpudump_frame_base != NULL && addr != NULL && plat_gpudump_frame_base <= addr) {
        off += (u32)(addr - plat_gpudump_frame_base); /* splits move the buffer start on; the lists are contiguous */
        addr = (u32*)plat_gpudump_frame_base;
    }
    dump_note(seq, frame, addr, off, verts, vert_bytes, idx, idx_bytes, 0);
}

/* The same with the list given (switch gxsubmit: the native frame's own blocks, not citro3d's buffer). The frame's
 * lists are the ones the port's queue was given since the last record (pieces, in queue order); addr/words only
 * describe the block buffer. Nothing is dropped: no C3D_FrameEnd list follows a native frame. */
void plat_gpudump_record_list(u32 seq, u32 frame, const u32* addr, u32 words, const void* verts, u32 vert_bytes,
                              const void* idx, u32 idx_bytes) {
    dump_note(seq, frame, addr, words, verts, vert_bytes, idx, idx_bytes, 1);
}

static void dump_note(u32 seq, u32 frame, const u32* addr, u32 words, const void* verts, u32 vert_bytes, const void* idx,
                      u32 idx_bytes, int native) {
    ListNote n = {seq, frame, s_last.valid && s_last.seq == seq ? s_last.part + 1 : 0, addr, words, (uintptr_t)verts,
                  (uintptr_t)idx, vert_bytes, idx_bytes, addr != NULL, 0, {{0}}, native};
    u32 na = __atomic_exchange_n(&s_acc_n, 0, __ATOMIC_ACQ_REL);
    n.nacc = na < ACC_MAX ? na : ACC_MAX;
    memcpy(n.acc, s_acc, n.nacc * sizeof(AccList));
    s_acc_drop = native ? NULL : addr;
    s_last = n;
    if (s_target_frame >= 0 && (int)frame == s_target_frame && addr != NULL) {
        /* The card writes take seconds on the console (#964: over 10 s for one record's files, the render thread in
         * phase 7 meanwhile). The watchdog is held, as for the hang dump: before, it fired during the write and its
         * crash path then counted as a GPU hang at this record. */
        u64 t0 = svcGetSystemTick();
        plat_wd_hold(1);
        /* the file names carry the path (and gpudumptag=NAME), so an SP and a D run do not overwrite each other */
        char dtag[40], extra[16];
        if (!plat_switch_value("gpudumptag", extra, sizeof(extra))) {
            extra[0] = 0;
        }
        snprintf(dtag, sizeof(dtag), "dump_%s%s%s", plat_path_sp() ? "sp" : "d", extra[0] ? "_" : "", extra);
        write_files(dtag, &n, NULL);
        plat_wd_hold(0);
        PLOG_I("gpudump: the dump of record %lu took %lu ms on the render thread", (unsigned long)seq,
               (unsigned long)((svcGetSystemTick() - t0) / (SYSCLOCK_ARM11 / 1000u)));
    }
}

/* Game thread, on the first fence timeout. seq is the record the game thread waits for to be done; the GPU
 * is stuck on the one after the last done record. */
void plat_gpudump_hang(u32 seq, u32 done, u32 game_frame, const char* phase_line) {
    if (s_hang_done) {
        return;
    }
    s_hang_done = 1;
    ListNote n = s_last; /* a copy: the render thread may still change it */
    char extra[200];
    snprintf(extra, sizeof(extra), "waiting_for=%lu\ndone=%lu\ngame_frame=%lu\n%s", (unsigned long)seq, (unsigned long)done,
             (unsigned long)game_frame, phase_line != NULL ? phase_line : "");
    if (!n.valid || (n.words == 0 && n.nacc == 0)) {
        PLOG_W("gpudump: hang at seq %lu (done %lu): no command list was recorded", (unsigned long)seq,
               (unsigned long)done);
        return;
    }
    if (n.seq != done + 1) {
        snprintf(extra + strlen(extra), sizeof(extra) - strlen(extra), "\nnote=last list is record %lu, the GPU is on %lu",
                 (unsigned long)n.seq, (unsigned long)(done + 1));
    }
    u64 t0 = svcGetSystemTick();
    write_files("hang", &n, extra);
    PLOG_W("gpudump: the hang dump took %lu ms (the watchdog is held meanwhile)",
           (unsigned long)((svcGetSystemTick() - t0) / (SYSCLOCK_ARM11 / 1000u)));
}

/* Test aid (switch gpuhangtest=N): true for the record of game frame N. The render thread stops where
 * C3D_FrameBegin would wait for a GPU that never finishes, the console's hang state, so the fence timeout dump, the
 * watchdog report and the recovery can be tried in Azahar. */
int plat_gpudump_test_hang(u32 frame) { return s_test_hang >= 0 && (int)frame == s_test_hang; }

/* The same from game frame N on (switch gpuhangtimes=K lets K records pretend to hang, one after the other). */
int plat_gpudump_test_hang_from(u32 frame) { return s_test_hang >= 0 && (int)frame >= s_test_hang; }
