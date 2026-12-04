/* In-game development tool: the PICA rules probe (libs/ctr-devkit/gpuprobe, ctrdk/gpuprobe.h).
 *
 * Switch "gpuprobe" (development builds only; a release build ignores it) makes the process run the
 * probe INSTEAD of the game: boot.c calls plat_gpuprobe_mode_run() after the log, crash handler,
 * watchdog and devupdate server are up and before any game or GPU init. It never returns: after the
 * probe it keeps the devupdate server answering (restart, push, files get) until START or a relaunch.
 *
 *   gpuprobe              run the probe
 *   probefresh            ignore the journal, run every case again (without it a restart resumes after a FAULT)
 *   probeselftest         add the case that never submits (tests the timeout and the reset)
 *   probe=ids             only these case ids, groups, or prefix* (comma list)
 *   probesafe             skip the cases that may fault memory
 *   probetimeout=ms       wait per case
 *   gpuprobe=cost         the PICA cost probe instead (last paragraph); probe=ids selects its cases (groups cost,
 *                         costvtx, texfill, texchg, state, lists; or ids and prefix*), probetimeout=ms is the wait
 *                         per frame (default 3000)
 *
 * Output: sdmc:/3ds/ttyd/gpuprobe.txt (table), gpuprobe.journal, gpuprobe/<case>.bin; from the PC:
 *   devupdate.py files get @/gpuprobe.txt
 * The log line "GPUPROBE DONE ..." gives the summary.
 *
 * The cost probe (docs/PORT_3DS_60FPS_PATH.md item 0.4) measures what the PICA charges, with citro3d and the
 * game's vertex shader (shaders/gx.v.pica): the time of a frame (C3D_GetDrawingTime) with N full-target quads
 * against one with fewer gives the ns per pixel of a target and mode; 30,000 vertices of zero-area triangles
 * with lighting off and on give the ns per vertex. Output sdmc:/3ds/ttyd/gpuprobe_cost.txt; the log has
 * "gpuprobe cost:" lines and "GPUPROBE COST DONE ...".
 */
#include <stdio.h>
#include <string.h>

#include <citro3d.h>
#include <stdarg.h>

#include "ctrdk/gpureset.h"
#include "ctrdk/gpuprobe.h"
#include "gx_shbin.h"
#include "probe_min_shbin.h"
#include "plat_internal.h"

#define PROBE_DIR "sdmc:/3ds/ttyd" /* devupdate's read-only folder: files get @/gpuprobe.txt */

static int s_mode;

/* The switch is honoured in development builds only. */
int plat_gpuprobe_mode(void) { return s_mode; }
int plat_gpuprobe_requested(void) { return plat_is_dev_build() && plat_switch_has("gpuprobe"); }

static void probe_log(const char* line, void* user) {
    (void)user;
    PLOG_I("%s", line);
}

/* dt_tile reference: the game's CPU texture tiler, when the game links one (weak: the platform does not need it).
 * Arguments as GpuProbeConfig.tile_ref; returns 0 for a format the game does not tile. */
int plat_probe_tile_ref(int fmt, const unsigned char* rgba, unsigned w, unsigned h, unsigned char* out)
    __attribute__((weak));

static int tile_ref(int fmt, const unsigned char* rgba, unsigned w, unsigned h, unsigned char* out, void* user) {
    (void)user;
    return plat_probe_tile_ref != NULL ? plat_probe_tile_ref(fmt, rgba, w, h, out) : 0;
}

/* QTM for the cb_qtm/vb_qtm/ib_qtm cases: the free part of the application's 2 MiB after the placements
 * (the log slots). CPU 0x1E800000 + n is physical 0x1F000000 + n (port3ds/rsf/ttyd.rsf, plat/memplace.c). */
#define PROBE_QTM_VADDR 0x1E800000u
#define PROBE_QTM_PADDR 0x1F000000u
#define PROBE_QTM_BYTES (64u * 1024u)

static void qtm_for_probe(GpuProbeConfig* pc) {
    uint32_t used = 0, total = 0;
    plat_qtm_usage(&used, &total);
    uint32_t off = (used + 0xFFFu) & ~0xFFFu;
    if (!plat_qtm_available() || off + PROBE_QTM_BYTES > total) {
        PLOG_I("gpuprobe mode: no QTM for the probe (mapped %d, %lu of %lu bytes placed)", plat_qtm_available(),
               (unsigned long)used, (unsigned long)total);
        return;
    }
    pc->qtm = (void*)(uintptr_t)(PROBE_QTM_VADDR + off);
    pc->qtm_bytes = PROBE_QTM_BYTES;
    pc->qtm_phys = PROBE_QTM_PADDR + off;
    PLOG_I("gpuprobe mode: QTM for the probe at %08lX (physical %08lX), %u bytes", (unsigned long)(PROBE_QTM_VADDR + off),
           (unsigned long)pc->qtm_phys, PROBE_QTM_BYTES);
}

static bool on_emulator(void) {
    s64 v = 0, lv = -1;
    bool citra = R_SUCCEEDED(svcGetSystemInfo(&v, 0x20000, 0)) && v == 1;
    bool lq = R_SUCCEEDED(svcGetSystemInfo(&lv, 0x10000, 0));
    return citra || (lq && lv == 0);
}

static void show(const char* l1, const char* l2) {
    consoleInit(GFX_TOP, NULL);
    printf("\n  TTYD 3DS port: GPU probe mode\n  build %s\n\n  %s\n  %s\n\n  The game does not start in this mode.\n"
           "  devupdate.py restart \"<switches>\" to leave.\n  START: exit\n",
           plat_build_string(), l1, l2);
    gfxFlushBuffers();
    gfxSwapBuffers();
}


/* ---- The PICA cost probe (gpuprobe=cost) ---------------------------------------------------------------- */

#define COST_FILE PROBE_DIR "/gpuprobe_cost.txt"
#define COST_NLO 2     /* quads in the short frame */
#define COST_NHI 10    /* quads in the long frame */
#define COST_REPS 3    /* each frame length is measured this often; the least time counts */
#define COST_VTX 30000 /* vertices of zero-area triangles (a multiple of 3) */
#define COST_TEX_W 512 /* the texture the textured modes sample (an EFB copy is about this size) */
#define COST_TEX_H 512
#define COST_DEFAULT_TIMEOUT_MS 3000
#define SM_N 200      /* small quads per frame in the texture change, state and list cases */
#define SM_SIDE 16    /* their side in pixels: the fill is negligible */
#define SM_NTEX 16    /* most textures a change case cycles through */
#define STAGE_BYTES (512u * 512u * 4u) /* the largest texture: 512x512 RGBA8 */

typedef struct { /* the game's CPU-path vertex (plat/gpu.c s_attr): clip position, colour, three texture coordinates */
    float pos[4];
    u8 clr[4];
    float tc[3][2];
} CostQuadVtx;

typedef struct { /* the shader path's layout: position, colour, normal (v0, v1, v5) */
    float pos[3];
    u8 clr[4];
    float nrm[3];
} CostTriVtx;

enum { COST_FLAT, COST_BLEND, COST_DEPTH, COST_TEX_VRAM, COST_TEX_LIN, COST_NMODES };
#define COST_TEX_FILL COST_NMODES /* the texture-format cases: the texture is cs.fill_tex (not a table mode) */
static const char* const k_mode_name[COST_NMODES] = {"flat", "blend", "depth", "texvram", "texlin"};

static struct {
    int hung; /* a frame did not finish in time: nothing more runs, nothing is freed */
    int timeout_ms;
    const char* only;
    int measured, skipped;
    DVLB_s* dvlb;
    shaderProgram_s prog, prog_min; /* prog_min: probe_min.v.pica (costvtx_min) */
    DVLB_s* dvlb_min;
    int m_clip, m_vscale, m_clrmix, m_matclr, m_texrow;
    int u_rot0, u_rot1, u_vsh, u_clip, u_texsel, u_vscale, u_clrmix, u_matclr, u_lit, u_eyerow, u_nrmrow, u_amb;
    int u_tg[3]; /* the texture unit bools (vshslim) */
    int u_dmode, u_amode, u_lpos, u_ldir, u_lcol, u_lka, u_lkk, u_lcount, u_lsel, u_ambmix;
    C3D_AttrInfo quad_attr, tri_attr;
    C3D_BufInfo quad_buf, tri_buf;
    CostQuadVtx* quads; /* COST_NHI quads of 4 vertices, linear */
    CostTriVtx* tris;   /* COST_VTX vertices, linear */
    C3D_Tex tex_vram, tex_lin;
    int have_tex_vram, have_tex_lin;
    /* the texture format, texture change, state and list cases */
    u32* stage;         /* linear staging buffer: random bytes every texture is loaded from */
    CostQuadVtx* smalls; /* SM_N small quads of 4 vertices, linear */
    C3D_BufInfo small_buf;
    C3D_Tex ctex[SM_NTEX];
    int nctex;
    C3D_Tex* fill_tex;
    u8* qtm_base;      /* the free QTM for the probe textures (NULL: none) */
    u32 qtm_bytes, qtm_next;
} cs;

static void cost_out(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void cost_out(const char* fmt, ...) {
    FILE* f = fopen(COST_FILE, "a"); /* closed per line: a crash or freeze keeps what was measured */
    if (f == NULL) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fclose(f);
}

static void cost_row(const char* id, const char* group, const char* result, double ns, const char* unit, double lo_ms,
                     double hi_ms, const char* note) {
    cost_out("%-40s %-7s %-6s %10.3f %-4s %9.4f %9.4f  %s\n", id, group, result, ns, unit, lo_ms, hi_ms, note);
}

/* The shader's texture unit bools (bit u: unit u runs); a shader without them ignores the call. */
static void cost_tg_bools(int mask) {
    for (int u = 0; u < 3; u++) {
        if (cs.u_tg[u] >= 0) {
            C3D_BoolUnifSet(GPU_VERTEX_SHADER, cs.u_tg[u], (mask >> u & 1) != 0);
        }
    }
}

/* probe=ids: a comma list of case ids, groups ("cost", "costvtx") or prefix*; none selects all */
static int cost_selected(const char* id, const char* group) {
    if (cs.only == NULL || cs.only[0] == '\0') {
        return 1;
    }
    char buf[128];
    snprintf(buf, sizeof buf, "%s", cs.only);
    for (char* tok = strtok(buf, ","); tok != NULL; tok = strtok(NULL, ",")) {
        size_t n = strlen(tok);
        if (n > 0 && tok[n - 1] == '*') {
            if (strncmp(id, tok, n - 1) == 0) {
                return 1;
            }
        } else if (strcmp(id, tok) == 0 || strcmp(group, tok) == 0) {
            return 1;
        }
    }
    return 0;
}

/* C3D_FrameBegin that gives up: true when the frame is open */
static int cost_begin(void) {
    u64 t0 = osGetTime();
    while (!C3D_FrameBegin(C3D_FRAME_NONBLOCK)) {
        if (osGetTime() - t0 > (u64)cs.timeout_ms) {
            PLOG_E("gpuprobe cost: the GPU did not finish a frame in %d ms: the probe stops", cs.timeout_ms);
            cs.hung = 1;
            return 0;
        }
        svcSleepThread(100 * 1000);
        plat_wd_progress();
    }
    return 1;
}

static void cost_uniform_rows(int loc, int n, const float* v) {
    for (int i = 0; i < n; i++) {
        C3D_FVUnifSet(GPU_VERTEX_SHADER, loc + i, v[4 * i], v[4 * i + 1], v[4 * i + 2], v[4 * i + 3]);
    }
}

/* State shared by every draw: no culling, tests and fog; one texture environment stage. */
static void cost_common_state(int textured) {
    C3D_BindProgram(&cs.prog);
    C3D_TexEnv* env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_Both, textured ? GPU_TEXTURE0 : GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    for (int i = 1; i < 6; i++) {
        C3D_TexEnvInit(C3D_GetTexEnv(i));
    }
    C3D_CullFace(GPU_CULL_NONE);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_FogGasMode(GPU_NO_FOG, GPU_PLAIN_DENSITY, false);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    C3D_DepthMap(true, -1.0f, 0.0f);
}

/* One frame of nq full-target quads in `mode` on rt; true when it was submitted. */
static int cost_quad_frame(C3D_RenderTarget* rt, int mode, int nq) {
    if (!cost_begin()) {
        return 0;
    }
    C3D_FrameDrawOn(rt);
    int tex = mode == COST_TEX_VRAM || mode == COST_TEX_LIN || mode == COST_TEX_FILL;
    cost_common_state(tex);
    if (tex) {
        C3D_TexBind(0, mode == COST_TEX_FILL ? cs.fill_tex : mode == COST_TEX_VRAM ? &cs.tex_vram : &cs.tex_lin);
    } else {
        C3D_TexBind(0, NULL); /* no unit stays enabled from an earlier case */
    }
    if (mode == COST_BLEND) {
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA,
                       GPU_ONE_MINUS_SRC_ALPHA);
    } else {
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    }
    C3D_DepthTest(mode == COST_DEPTH, GPU_ALWAYS, mode == COST_DEPTH ? GPU_WRITE_ALL : GPU_WRITE_COLOR);
    C3D_SetAttrInfo(&cs.quad_attr);
    C3D_SetBufInfo(&cs.quad_buf);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, cs.u_rot0, 1, 0, 0, 0); /* the CPU path: identity rotation */
    C3D_FVUnifSet(GPU_VERTEX_SHADER, cs.u_rot1, 0, 1, 0, 0);
    C3D_BoolUnifSet(GPU_VERTEX_SHADER, cs.u_vsh, false);
    C3D_BoolUnifSet(GPU_VERTEX_SHADER, cs.u_lit, false);
    cost_tg_bools(7);
    for (int i = 0; i < nq; i++) {
        if (mode == COST_DEPTH && i == 1) {
            /* the first quad filled the depth buffer (always passes); the rest pass the test one by one */
            C3D_DepthTest(true, GPU_LEQUAL, GPU_WRITE_ALL);
        }
        C3D_DrawArrays(GPU_TRIANGLE_STRIP, i * 4, 4);
    }
    C3D_FrameEnd(0);
    return 1;
}

/* Frame time in ms of nq quads: the next, empty frame's begin has waited for the drawing. -1: hung. */
static float cost_quad_time(C3D_RenderTarget* rt, int mode, int nq) {
    if (!cost_quad_frame(rt, mode, nq) || !cost_begin()) {
        return -1.0f;
    }
    float ms = C3D_GetDrawingTime();
    C3D_FrameEnd(0);
    return ms;
}

static void cost_make_quads(void) {
    static const float xy[4][2] = {{-1, 1}, {1, 1}, {-1, -1}, {1, -1}};
    static const float uv[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    for (int i = 0; i < COST_NHI; i++) {
        /* depth = -z: quad 0 far, then nearer and nearer, so every quad of the depth mode passes LEQUAL */
        float z = -(i == 0 ? 0.99f : 0.9f - 0.05f * (float)(i - 1));
        for (int k = 0; k < 4; k++) {
            CostQuadVtx* v = &cs.quads[i * 4 + k];
            v->pos[0] = xy[k][0];
            v->pos[1] = xy[k][1];
            v->pos[2] = z;
            v->pos[3] = 1.0f;
            v->clr[0] = 255;
            v->clr[1] = 128;
            v->clr[2] = 64;
            v->clr[3] = 128;
            for (int u = 0; u < 3; u++) {
                v->tc[u][0] = uv[k][0];
                v->tc[u][1] = uv[k][1];
            }
        }
    }
    GSPGPU_FlushDataCache(cs.quads, COST_NHI * 4 * sizeof(CostQuadVtx));
}

static void cost_make_tris(void) {
    for (int i = 0; i < COST_VTX; i++) { /* every triangle's three vertices at one point: zero area */
        CostTriVtx* v = &cs.tris[i];
        v->pos[0] = 0.25f;
        v->pos[1] = -0.25f;
        v->pos[2] = -0.5f;
        v->clr[0] = 200;
        v->clr[1] = 150;
        v->clr[2] = 100;
        v->clr[3] = 255;
        v->nrm[0] = 0.0f;
        v->nrm[1] = 0.0f;
        v->nrm[2] = 1.0f;
    }
    GSPGPU_FlushDataCache(cs.tris, COST_VTX * sizeof(CostTriVtx));
}

static const struct {
    int w, h;
    const char* name;
} k_cost_sizes[] = {{480, 800, "480x800"}, {512, 608, "efb512x608"}, {240, 400, "240x400"}};
static const struct {
    int fmt;
    const char* name;
} k_cost_colors[] = {{GPU_RB_RGBA8, "rgba8"}, {GPU_RB_RGB565, "rgb565"}};
static const struct {
    int fmt;
    const char* name;
} k_cost_depths[] = {{GPU_RB_DEPTH24_STENCIL8, "d24s8"}, {GPU_RB_DEPTH24, "d24"}, {GPU_RB_DEPTH16, "d16"}, {-1, "none"}};

static void cost_case_id(char* id, size_t n, int s, int c, int d, int m) {
    snprintf(id, n, "cost_%s_%s_%s_%s", k_cost_sizes[s].name, k_cost_colors[c].name, k_cost_depths[d].name,
             k_mode_name[m]);
}

/* Measures one quad case; writes its row; false when the probe must stop. */
static int cost_quad_case(int s, int c, int d, int mode, C3D_RenderTarget* rt, double* ns_out) {
    char id[56];
    cost_case_id(id, sizeof id, s, c, d, mode);
    *ns_out = -1.0;
    if (!cost_selected(id, "cost")) {
        return 1;
    }
    if (mode == COST_DEPTH && k_cost_depths[d].fmt < 0) {
        cost_row(id, "cost", "SKIP", 0, "px", 0, 0, "no depth buffer");
        cs.skipped++;
        return 1;
    }
    float lo = 1e9f, hi = 1e9f;
    for (int r = 0; r < COST_REPS; r++) {
        float a = cost_quad_time(rt, mode, COST_NLO);
        float b = a < 0 ? -1.0f : cost_quad_time(rt, mode, COST_NHI);
        if (a < 0 || b < 0) {
            cost_row(id, "cost", "HANG", 0, "px", 0, 0, "frame wait timed out");
            return 0;
        }
        lo = a < lo ? a : lo;
        hi = b < hi ? b : hi;
        plat_wd_progress();
    }
    int w = k_cost_sizes[s].w, h = k_cost_sizes[s].h;
    double ns = (double)(hi - lo) * 1e6 / (double)(COST_NHI - COST_NLO) / ((double)w * (double)h);
    char note[64];
    snprintf(note, sizeof note, "%d vs %d quads of %dx%d%s", COST_NLO, COST_NHI, w, h, hi <= lo ? " (no difference)" : "");
    cost_row(id, "cost", "OK", ns, "px", lo, hi, note);
    cs.measured++;
    *ns_out = ns;
    return 1;
}

/* All targets of one pass: modes first..last (the non-textured modes never bind a texture, so no unit stays
 * enabled from an earlier case). */
static void cost_quad_pass(int first, int last) {
    for (int s = 0; s < 3 && !cs.hung; s++) {
        for (int c = 0; c < 2 && !cs.hung; c++) {
            for (int d = 0; d < 4 && !cs.hung; d++) {
                int any = 0;
                for (int m = first; m <= last; m++) {
                    char id[56];
                    cost_case_id(id, sizeof id, s, c, d, m);
                    any |= cost_selected(id, "cost");
                }
                if (!any) {
                    continue;
                }
                C3D_RenderTarget* rt =
                    C3D_RenderTargetCreate((u32)k_cost_sizes[s].w, (u32)k_cost_sizes[s].h,
                                           (GPU_COLORBUF)k_cost_colors[c].fmt, k_cost_depths[d].fmt);
                if (rt == NULL) {
                    PLOG_W("gpuprobe cost: no VRAM for %s %s %s: skipped", k_cost_sizes[s].name,
                           k_cost_colors[c].name, k_cost_depths[d].name);
                    for (int m = first; m <= last; m++) {
                        char id[56];
                        cost_case_id(id, sizeof id, s, c, d, m);
                        if (cost_selected(id, "cost")) {
                            cost_row(id, "cost", "SKIP", 0, "px", 0, 0, "target allocation failed");
                            cs.skipped++;
                        }
                    }
                    continue;
                }
                double ns[COST_NMODES];
                for (int m = first; m <= last; m++) {
                    ns[m] = -1.0;
                }
                for (int m = first; m <= last && !cs.hung; m++) {
                    if ((m == COST_TEX_VRAM && !cs.have_tex_vram) || (m == COST_TEX_LIN && !cs.have_tex_lin)) {
                        char id[56];
                        cost_case_id(id, sizeof id, s, c, d, m);
                        if (cost_selected(id, "cost")) {
                            cost_row(id, "cost", "SKIP", 0, "px", 0, 0, "texture allocation failed");
                            cs.skipped++;
                        }
                        continue;
                    }
                    if (!cost_quad_case(s, c, d, m, rt, &ns[m])) {
                        break;
                    }
                }
                if (!cs.hung) {
                    char line[200];
                    int n = snprintf(line, sizeof line, "gpuprobe cost: %s %s %s ns/px:", k_cost_sizes[s].name,
                                     k_cost_colors[c].name, k_cost_depths[d].name);
                    for (int m = first; m <= last && n > 0 && n < (int)sizeof line; m++) {
                        n += snprintf(line + n, sizeof line - (size_t)n, " %s %.3f", k_mode_name[m], ns[m]);
                    }
                    PLOG_I("%s", line);
                    /* idle: the last frame was an empty one whose begin waited for the drawing */
                    C3D_RenderTargetDelete(rt);
                }
            }
        }
    }
}

/* A vertex run: the draw one frame makes: nv vertices (or indices) of zero-area triangles through the shader path. */
typedef struct {
    const C3D_BufInfo* buf; /* the vertex buffer (NULL: cs.tri_buf, linear) */
    int lit, tg;            /* light block, texture unit mask */
    int min;                /* 1: the 17-instruction shader (probe_min.v.pica) instead of gx.v.pica */
    const u16* idx;         /* NULL: nv vertices from the buffer start; else nv indices (linear, u16) */
} CostVtxRun;

/* The short frame of a vertex row is not empty: it draws one triangle. C3D_GetDrawingTime of a frame without a draw
 * returned the time of the frame before it (console 2026-12-03: the lo of a row was the hi of the row before), so an
 * empty frame is not a baseline. */
#define COST_BASE_VTX 3

/* One frame of nv vertices; its time in ms (the next, empty frame's begin has waited for it). -1: hung. */
static float cost_tri_time(C3D_RenderTarget* rt, int nv, const CostVtxRun* run) {
    if (!cost_begin()) {
        return -1.0f;
    }
    C3D_FrameDrawOn(rt);
    cost_common_state(0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_SetAttrInfo(&cs.tri_attr);
    C3D_SetBufInfo((C3D_BufInfo*)(run->buf != NULL ? run->buf : &cs.tri_buf));
    C3D_FixedAttribSet(2, 0, 0, 0, 0);
    C3D_FixedAttribSet(3, 0, 0, 0, 0);
    C3D_FixedAttribSet(4, 0, 0, 0, 0);
    static const float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    static const float one4[4] = {1, 1, 1, 1}, zero4[4] = {0, 0, 0, 0}, sel[4] = {1, 0, 0, 0};
    static const float dmode[4] = {0, 1, 0, 0}, lsel[4] = {0, 1, 0, 0};
    static const float lpos[4] = {1, 2, 3, 0}, ldir[4] = {0, 0, 1, 0}, lcol[4] = {1, 1, 1, 0}, lka[4] = {1, 0, 0, 0};
    if (run->min) {
        C3D_BindProgram(&cs.prog_min);
        cost_uniform_rows(cs.m_clip, 4, ident);
        cost_uniform_rows(cs.m_vscale, 1, one4);
        cost_uniform_rows(cs.m_clrmix, 1, one4);
        cost_uniform_rows(cs.m_matclr, 1, zero4);
        for (int i = 0; i < 3; i++) {
            cost_uniform_rows(cs.m_texrow + i, 1, sel);
        }
    } else {
        cost_uniform_rows(cs.u_clip, 4, ident);
        cost_uniform_rows(cs.u_eyerow, 3, ident);
        cost_uniform_rows(cs.u_nrmrow, 3, ident);
        cost_uniform_rows(cs.u_vscale, 1, one4);
        cost_uniform_rows(cs.u_clrmix, 1, one4);
        cost_uniform_rows(cs.u_matclr, 1, zero4);
        for (int i = 0; i < 3; i++) {
            cost_uniform_rows(cs.u_texsel + i, 1, sel);
        }
        cost_uniform_rows(cs.u_amb, 1, zero4);
        cost_uniform_rows(cs.u_ambmix, 1, zero4);
        cost_uniform_rows(cs.u_dmode, 1, dmode);
        cost_uniform_rows(cs.u_amode, 1, dmode);
        cost_uniform_rows(cs.u_lsel, 1, lsel);
        cost_uniform_rows(cs.u_lpos, 1, lpos);
        cost_uniform_rows(cs.u_ldir, 1, ldir);
        cost_uniform_rows(cs.u_lcol, 1, lcol);
        cost_uniform_rows(cs.u_lka, 1, lka);
        cost_uniform_rows(cs.u_lkk, 1, lka);
        C3D_IVUnifSet(GPU_VERTEX_SHADER, cs.u_lcount, 0, 0, 1, 0); /* one light */
        C3D_BoolUnifSet(GPU_VERTEX_SHADER, cs.u_vsh, true);
        C3D_BoolUnifSet(GPU_VERTEX_SHADER, cs.u_lit, run->lit != 0);
        cost_tg_bools(run->tg);
    }
    if (nv > 0) {
        if (run->idx != NULL) {
            C3D_DrawElements(GPU_TRIANGLES, nv, C3D_UNSIGNED_SHORT, run->idx);
        } else {
            C3D_DrawArrays(GPU_TRIANGLES, 0, nv);
        }
    }
    C3D_FrameEnd(0);
    if (!cost_begin()) {
        return -1.0f;
    }
    float ms = C3D_GetDrawingTime();
    C3D_FrameEnd(0);
    return ms;
}

/* One vertex row: its own short frame (COST_BASE_VTX vertices) and its own long frame (COST_VTX), COST_REPS times
 * each, the least of each kept. A row with hi <= lo is an ERROR (a measurement that proves nothing is not "0 ns").
 * false: a frame hung. */
static int cost_vtx_row(const char* id, const CostVtxRun* run, C3D_RenderTarget* rt, const char* what, double* ns_out) {
    float lo = 1e9f, hi = 1e9f, sa[COST_REPS], sb[COST_REPS];
    *ns_out = -1.0;
    for (int r = 0; r < COST_REPS; r++) {
        float a = cost_tri_time(rt, COST_BASE_VTX, run);
        float b = a < 0 ? -1.0f : cost_tri_time(rt, COST_VTX, run);
        if (a < 0 || b < 0) {
            cost_row(id, "costvtx", "HANG", 0, "vtx", 0, 0, "frame wait timed out");
            return 0;
        }
        sa[r] = a;
        sb[r] = b;
        lo = a < lo ? a : lo;
        hi = b < hi ? b : hi;
        plat_wd_progress();
    }
    char note[200];
    snprintf(note, sizeof note, "%d vs %d vertices, %s; lo %.3f %.3f %.3f hi %.3f %.3f %.3f", COST_BASE_VTX, COST_VTX, what,
             sa[0], sa[1], sa[2], sb[0], sb[1], sb[2]);
    if (!(hi > lo)) {
        cost_row(id, "costvtx", "ERROR", 0, "vtx", lo, hi, note);
        PLOG_W("gpuprobe cost: %s: lo %.4f ms is not below hi %.4f ms: no measurement", id, (double)lo, (double)hi);
        cs.skipped++;
        return 1;
    }
    double ns = (double)(hi - lo) * 1e6 / (double)(COST_VTX - COST_BASE_VTX);
    cost_row(id, "costvtx", "OK", ns, "vtx", lo, hi, note);
    cs.measured++;
    *ns_out = ns;
    return 1;
}

/* The vertex cases: id, light block, texture units that run (bit mask). costvtx_unlit and costvtx_lit run all three
 * units, as the shader did before vshslim. The slim cases give the shader path's cost with the units skipped (vshslim=1:
 * a draw with one texture runs unit 0 only, an untextured one none). The last row repeats the first: the probe's first
 * case may carry a one-time cost. */
typedef struct {
    const char* id;
    int lit, tg;
    const char* what;
} CostVtxCase;
static const CostVtxCase k_vtx_cases[] = {
    {"costvtx_unlit", 0, 7, "lighting off, 3 texture units"},
    {"costvtx_lit", 1, 7, "lighting on (1 light), 3 texture units"},
    {"costvtx_slim_tex1", 0, 1, "lighting off, texture unit 0 only (vshslim, one texture)"},
    {"costvtx_slim_none", 0, 0, "lighting off, no texture unit (vshslim, untextured)"},
    {"costvtx_slim_lit_tex1", 1, 1, "lighting on (1 light), texture unit 0 only (vshslim)"},
    {"costvtx_slim_lit_none", 1, 0, "lighting on (1 light), no texture unit (vshslim)"},
    {"costvtx_unlit_again", 0, 7, "as costvtx_unlit, measured last (order effect)"},
};
#define COST_NVTX ((int)(sizeof k_vtx_cases / sizeof k_vtx_cases[0]))

/* The 240x400 target of the vertex rows; NULL with *why set when it or the vertex buffer is missing. */
static C3D_RenderTarget* cost_vtx_target(const char** why) {
    C3D_RenderTarget* rt = NULL;
    *why = NULL;
    if (cs.tris == NULL) {
        *why = "vertex buffer allocation failed";
    } else if ((rt = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, -1)) == NULL) {
        *why = "target allocation failed";
    }
    return rt;
}

static void cost_vertex_cases(void) {
    int any = 0;
    for (int k = 0; k < COST_NVTX; k++) {
        any |= cost_selected(k_vtx_cases[k].id, "costvtx");
    }
    if (!any || cs.hung) {
        return;
    }
    const char* why;
    C3D_RenderTarget* rt = cost_vtx_target(&why);
    if (why != NULL) {
        PLOG_W("gpuprobe cost: vertex cases skipped: %s", why);
        for (int k = 0; k < COST_NVTX; k++) {
            if (cost_selected(k_vtx_cases[k].id, "costvtx")) {
                cost_row(k_vtx_cases[k].id, "costvtx", "SKIP", 0, "vtx", 0, 0, why);
                cs.skipped++;
            }
        }
        return;
    }
    double res[COST_NVTX];
    for (int k = 0; k < COST_NVTX; k++) {
        res[k] = -1.0;
    }
    for (int k = 0; k < COST_NVTX && !cs.hung; k++) {
        const CostVtxCase* vc = &k_vtx_cases[k];
        if (!cost_selected(vc->id, "costvtx")) {
            continue;
        }
        if (vc->tg != 7 && cs.u_tg[0] < 0) {
            cost_row(vc->id, "costvtx", "SKIP", 0, "vtx", 0, 0, "the shader has no texture unit bools");
            cs.skipped++;
            continue;
        }
        const CostVtxRun run = {NULL, vc->lit, vc->tg, 0, NULL};
        if (!cost_vtx_row(vc->id, &run, rt, vc->what, &res[k])) {
            cs.hung = 1;
        }
    }
    if (!cs.hung) {
        char line[240];
        int n = snprintf(line, sizeof line, "gpuprobe cost: %d zero-area triangle vertices ns/vtx:", COST_VTX);
        for (int k = 0; k < COST_NVTX && n > 0 && n < (int)sizeof line; k++) {
            n += snprintf(line + n, sizeof line - (size_t)n, " %s %.3f", k_vtx_cases[k].id + 8, res[k]);
        }
        PLOG_I("%s", line);
        C3D_RenderTargetDelete(rt);
    }
}

/* ---- Texture format, texture change, state and list cases ------------------------------------------------ */

/* Where a texture lives. QTM is the New 3DS extra RAM (the free part of the 2 MiB application window; the PICA
 * reads it as fast as VRAM, console 2026-11-30 qtmbench). */
enum { PL_VRAM, PL_LIN, PL_QTM, PL_N };
static const char* const k_place_name[PL_N] = {"vram", "lin", "qtm"};

/* probe=ids: true when a case id starting with `prefix` (or the group) can be selected */
static int cost_any_selected(const char* group, const char* prefix) {
    if (cs.only == NULL || cs.only[0] == '\0') {
        return 1;
    }
    char buf[128];
    snprintf(buf, sizeof buf, "%s", cs.only);
    size_t pn = strlen(prefix);
    for (char* tok = strtok(buf, ","); tok != NULL; tok = strtok(NULL, ",")) {
        size_t n = strlen(tok);
        if (strcmp(tok, group) == 0 || strncmp(tok, prefix, pn) == 0) {
            return 1;
        }
        if (n > 0 && tok[n - 1] == '*' && strncmp(prefix, tok, n - 1) == 0) {
            return 1;
        }
    }
    return 0;
}

/* Times of nlo and nhi units of one frame kind: the least of COST_REPS each; false when the GPU hung. */
typedef float (*CostTimeFn)(C3D_RenderTarget* rt, const void* arg, int n);

static int cost_lohi(CostTimeFn fn, C3D_RenderTarget* rt, const void* arg, int nlo, int nhi, float* lo, float* hi) {
    *lo = 1e9f;
    *hi = 1e9f;
    for (int r = 0; r < COST_REPS; r++) {
        float a = fn(rt, arg, nlo);
        float b = a < 0 ? -1.0f : fn(rt, arg, nhi);
        if (a < 0 || b < 0) {
            return 0;
        }
        *lo = a < *lo ? a : *lo;
        *hi = b < *hi ? b : *hi;
        plat_wd_progress();
    }
    return 1;
}

/* QTM arena for the probe textures: the free part of the application window, handed out in order and reset
 * between cases. Empty (qtm_bytes 0) with no QTM, on an emulator (Azahar faults on a command list at a QTM
 * address) or when the window is full. */
static void cost_qtm_init(void) {
    uint32_t used = 0, total = 0;
    plat_qtm_usage(&used, &total);
    uint32_t off = (used + 0xFFFu) & ~0xFFFu;
    cs.qtm_base = NULL;
    cs.qtm_bytes = 0;
    cs.qtm_next = 0;
    if (on_emulator()) {
        PLOG_I("gpuprobe cost: QTM placement skipped on an emulator");
    } else if (!plat_qtm_available() || off + 0x10000u > total) {
        PLOG_I("gpuprobe cost: no free QTM (mapped %d, %lu of %lu bytes placed): the qtm rows are skipped",
               plat_qtm_available(), (unsigned long)used, (unsigned long)total);
    } else {
        cs.qtm_base = (u8*)(uintptr_t)(PROBE_QTM_VADDR + off);
        cs.qtm_bytes = total - off;
        PLOG_I("gpuprobe cost: QTM for the textures at %08lX, %lu bytes free", (unsigned long)(PROBE_QTM_VADDR + off),
               (unsigned long)cs.qtm_bytes);
    }
}

static void* cost_qtm_take(u32 bytes) {
    u32 at = (cs.qtm_next + 255u) & ~255u;
    if (cs.qtm_base == NULL || at + bytes > cs.qtm_bytes) {
        return NULL;
    }
    cs.qtm_next = at + bytes;
    return cs.qtm_base + at;
}

/* The vertex cases that change what the PICA reads or runs. They run at the end of the probe (after every other
 * group): a vertex buffer in QTM or a new shader may hang the GPU, and a hang stops the probe. Order: linear (the
 * reference, the shader of costvtx_slim_tex1), indices that reuse vertices, VRAM, QTM, the minimal shader last.
 * The CPU never writes VRAM (its mapping of VRAM is read-only): the VRAM copy is a GPU copy (C3D_TexLoadImage into a
 * VRAM texture whose memory is the vertex buffer). */
#define IDX_DISTINCT 10000 /* vertices the reuse row's 30,000 indices point at */

static void cost_vertex_extra(void) {
    static const char* const k_ids[] = {"costvtx_lin", "costvtx_idx_reuse", "costvtx_vram", "costvtx_qtm", "costvtx_min"};
    int any = 0;
    for (int k = 0; k < 5; k++) {
        any |= cost_selected(k_ids[k], "costvtx");
    }
    if (!any || cs.hung) {
        return;
    }
    const char* why;
    C3D_RenderTarget* rt = cost_vtx_target(&why);
    if (why != NULL) {
        PLOG_W("gpuprobe cost: extra vertex cases skipped: %s", why);
        for (int k = 0; k < 5; k++) {
            if (cost_selected(k_ids[k], "costvtx")) {
                cost_row(k_ids[k], "costvtx", "SKIP", 0, "vtx", 0, 0, why);
                cs.skipped++;
            }
        }
        return;
    }
    double ns_lin = -1.0, ns_idx = -1.0, ns_vram = -1.0, ns_qtm = -1.0, ns_min = -1.0;
    if (cost_selected("costvtx_lin", "costvtx")) {
        const CostVtxRun run = {NULL, 0, 1, 0, NULL};
        if (!cost_vtx_row("costvtx_lin", &run, rt, "vertex buffer in linear memory, lighting off, unit 0 (reference)",
                          &ns_lin)) {
            cs.hung = 1;
        }
    }
    /* idx_reuse: triangle t uses vertices t, t+1, t+2 (mod 10,000): every vertex is used by three triangles in a row.
     * A post-transform cache makes the row cheaper than costvtx_lin (30,000 vertices), by up to two thirds. */
    if (!cs.hung && cost_selected("costvtx_idx_reuse", "costvtx")) {
        u16* idx = linearAlloc(COST_VTX * sizeof(u16));
        if (idx == NULL) {
            cost_row("costvtx_idx_reuse", "costvtx", "SKIP", 0, "vtx", 0, 0, "no linear memory for the indices");
            cs.skipped++;
        } else {
            for (int t = 0; t < COST_VTX / 3; t++) {
                for (int k = 0; k < 3; k++) {
                    idx[3 * t + k] = (u16)((t + k) % IDX_DISTINCT);
                }
            }
            GSPGPU_FlushDataCache(idx, COST_VTX * sizeof(u16));
            const CostVtxRun run = {NULL, 0, 1, 0, idx};
            if (!cost_vtx_row("costvtx_idx_reuse", &run, rt, "30000 u16 indices over 10000 vertices (strip order), unit 0",
                              &ns_idx)) {
                cs.hung = 1;
            } else {
                linearFree(idx);
            }
        }
    }
    /* vram: the vertices copied by the GPU into a VRAM texture's memory, read as the vertex buffer */
    if (!cs.hung && cost_selected("costvtx_vram", "costvtx")) {
        C3D_Tex vt;
        const u32 sbytes = 512u * 512u * 4u;
        u32* stage = linearAlloc(sbytes);
        int ok = stage != NULL && C3D_TexInitVRAM(&vt, 512, 512, GPU_RGBA8);
        if (!ok || vt.size < COST_VTX * sizeof(CostTriVtx)) {
            if (ok) {
                C3D_TexDelete(&vt);
            }
            if (stage != NULL) {
                linearFree(stage);
            }
            cost_row("costvtx_vram", "costvtx", "SKIP", 0, "vtx", 0, 0, "no VRAM or staging memory");
            cs.skipped++;
        } else {
            memset(stage, 0, sbytes);
            memcpy(stage, cs.tris, COST_VTX * sizeof(CostTriVtx));
            GSPGPU_FlushDataCache(stage, sbytes);
            C3D_TexLoadImage(&vt, stage, GPU_TEXFACE_2D, 0); /* a GPU copy into VRAM */
            C3D_BufInfo vb;
            BufInfo_Init(&vb);
            BufInfo_Add(&vb, vt.data, sizeof(CostTriVtx), 3, 0x210);
            const CostVtxRun run = {&vb, 0, 1, 0, NULL};
            if (!cost_vtx_row("costvtx_vram", &run, rt, "vertex buffer in VRAM, lighting off, unit 0", &ns_vram)) {
                cs.hung = 1;
            } else {
                C3D_TexDelete(&vt);
                linearFree(stage);
            }
        }
    }
    /* qtm: the New 3DS extra RAM (the free part of the application window); not on an emulator */
    if (!cs.hung && cost_selected("costvtx_qtm", "costvtx")) {
        cost_qtm_init();
        const u32 qbytes = COST_VTX * (u32)sizeof(CostTriVtx);
        void* q = cost_qtm_take(qbytes);
        if (q == NULL) {
            cost_row("costvtx_qtm", "costvtx", "SKIP", 0, "vtx", 0, 0, "no QTM (emulator, not mapped or full)");
            cs.skipped++;
        } else {
            memcpy(q, cs.tris, qbytes);
            GSPGPU_FlushDataCache(q, qbytes);
            C3D_BufInfo qb;
            BufInfo_Init(&qb);
            BufInfo_Add(&qb, cs.tris, sizeof(CostTriVtx), 3, 0x210); /* a valid address: the base is set next */
            qb.base_paddr = PROBE_QTM_PADDR + ((u32)(uintptr_t)q - PROBE_QTM_VADDR); /* CPU 0x1E800000 + n = physical 0x1F000000 + n */
            const CostVtxRun run = {&qb, 0, 1, 0, NULL};
            if (!cost_vtx_row("costvtx_qtm", &run, rt, "vertex buffer in QTM, lighting off, unit 0", &ns_qtm)) {
                cs.hung = 1;
            }
        }
    }
    /* min: the minimal shader (position, colour, texture coordinate 0: 17 instructions). A new shader: the last row. */
    if (!cs.hung && cost_selected("costvtx_min", "costvtx")) {
        if (cs.m_clip < 0 || cs.m_vscale < 0) {
            cost_row("costvtx_min", "costvtx", "SKIP", 0, "vtx", 0, 0, "the minimal shader lacks its uniforms");
            cs.skipped++;
        } else {
            const CostVtxRun run = {NULL, 0, 0, 1, NULL};
            if (!cost_vtx_row("costvtx_min", &run, rt, "17-instruction shader (probe_min.v.pica), linear buffer", &ns_min)) {
                cs.hung = 1;
            }
        }
    }
    if (!cs.hung) {
        PLOG_I("gpuprobe cost: ns/vtx lin %.3f idx_reuse %.3f vram %.3f qtm %.3f min %.3f", ns_lin, ns_idx, ns_vram,
               ns_qtm, ns_min);
        C3D_RenderTargetDelete(rt);
    }
}

/* One texture of the given format and size in the given place, loaded from the staging buffer. false when it
 * does not fit. A QTM texture is a linear texture whose data pointer is moved (the citro3d fields stay right);
 * it is never passed to C3D_TexDelete. */
static int cost_tex_make(C3D_Tex* t, int w, int h, int fmt, int place) {
    int ok = place == PL_VRAM ? C3D_TexInitVRAM(t, (u16)w, (u16)h, (GPU_TEXCOLOR)fmt)
                              : C3D_TexInit(t, (u16)w, (u16)h, (GPU_TEXCOLOR)fmt);
    if (!ok) {
        return 0;
    }
    if (t->size > STAGE_BYTES) {
        C3D_TexDelete(t);
        return 0;
    }
    if (place == PL_QTM) {
        void* q = cost_qtm_take((u32)t->size);
        if (q == NULL) {
            C3D_TexDelete(t);
            return 0;
        }
        linearFree(t->data);
        t->data = q;
        memcpy(q, cs.stage, t->size);
        GSPGPU_FlushDataCache(q, (u32)t->size);
    } else {
        C3D_TexLoadImage(t, cs.stage, GPU_TEXFACE_2D, 0); /* VRAM: a GPU copy; linear: a copy and a flush */
    }
    C3D_TexSetFilter(t, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(t, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    return 1;
}

static void cost_tex_free(C3D_Tex* t, int place) {
    if (place != PL_QTM) {
        C3D_TexDelete(t);
    }
}

/* the staging buffer (random bytes: a non-uniform pattern; any 64-bit block is a valid ETC1 block) and the small
 * quads; false when there is no linear memory */
static int cost_new_init(void) {
    cs.stage = linearAlloc(STAGE_BYTES);
    cs.smalls = linearAlloc(SM_N * 4 * sizeof(CostQuadVtx));
    if (cs.stage == NULL || cs.smalls == NULL) {
        PLOG_W("gpuprobe cost: no linear memory for the texture and state cases: skipped");
        if (cs.stage != NULL) {
            linearFree(cs.stage);
            cs.stage = NULL;
        }
        if (cs.smalls != NULL) {
            linearFree(cs.smalls);
            cs.smalls = NULL;
        }
        return 0;
    }
    u32 x = 0x2545F491u;
    for (u32 k = 0; k < STAGE_BYTES / 4; k++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        cs.stage[k] = x;
    }
    GSPGPU_FlushDataCache(cs.stage, STAGE_BYTES);
    BufInfo_Init(&cs.small_buf);
    BufInfo_Add(&cs.small_buf, cs.smalls, sizeof(CostQuadVtx), 5, 0x43210);
    cost_qtm_init();
    return 1;
}

static void cost_new_free(void) {
    if (cs.stage != NULL) {
        linearFree(cs.stage);
        cs.stage = NULL;
    }
    if (cs.smalls != NULL) {
        linearFree(cs.smalls);
        cs.smalls = NULL;
    }
}

/* SM_N quads of SM_SIDE x SM_SIDE pixels on a 240x400 target in a grid; the texture coordinates cover
 * SM_SIDE texels of a texture of `tex_size` (about one texel per pixel). */
static void cost_make_smalls(int tex_size) {
    float span = (float)SM_SIDE / (float)tex_size;
    float dx = 2.0f * (float)SM_SIDE / 240.0f, dy = 2.0f * (float)SM_SIDE / 400.0f;
    for (int i = 0; i < SM_N; i++) {
        float x0 = -1.0f + (float)(i % 12) * dx, y1 = 1.0f - (float)(i / 12) * dy;
        float xs[4] = {x0, x0 + dx, x0, x0 + dx}, ys[4] = {y1, y1, y1 - dy, y1 - dy};
        float us[4] = {0, span, 0, span}, vs[4] = {0, 0, span, span};
        for (int k = 0; k < 4; k++) {
            CostQuadVtx* v = &cs.smalls[i * 4 + k];
            v->pos[0] = xs[k];
            v->pos[1] = ys[k];
            v->pos[2] = -0.5f;
            v->pos[3] = 1.0f;
            v->clr[0] = 255;
            v->clr[1] = 128;
            v->clr[2] = 64;
            v->clr[3] = 255;
            for (int u = 0; u < 3; u++) {
                v->tc[u][0] = us[k];
                v->tc[u][1] = vs[k];
            }
        }
    }
    GSPGPU_FlushDataCache(cs.smalls, SM_N * 4 * sizeof(CostQuadVtx));
}

/* ---- group texfill: ns per pixel by texture format, placement and filter ---- */

static const struct {
    int fmt;
    const char* name;
} k_fill_fmts[] = {{GPU_RGBA8, "rgba8"},       {GPU_RGB8, "rgb8"}, {GPU_RGB565, "rgb565"}, {GPU_RGBA4, "rgba4"},
                   {GPU_RGBA5551, "rgba5551"}, {GPU_LA8, "la8"},   {GPU_L8, "l8"},         {GPU_ETC1, "etc1"},
                   {GPU_ETC1A4, "etc1a4"}};
#define FILL_NFMT ((int)(sizeof k_fill_fmts / sizeof k_fill_fmts[0]))

static float cost_fill_time(C3D_RenderTarget* rt, const void* arg, int n) {
    (void)arg;
    return cost_quad_time(rt, COST_TEX_FILL, n);
}

static float cost_flat_time(C3D_RenderTarget* rt, const void* arg, int n) {
    (void)arg;
    return cost_quad_time(rt, COST_FLAT, n);
}

/* One fill row for the id; false when the GPU hung. */
static int cost_fill_row(const char* id, CostTimeFn fn, C3D_RenderTarget* rt, const char* what, double* ns_out) {
    float lo, hi;
    *ns_out = -1.0;
    if (!cost_lohi(fn, rt, NULL, COST_NLO, COST_NHI, &lo, &hi)) {
        cost_row(id, "texfill", "HANG", 0, "px", 0, 0, "frame wait timed out");
        return 0;
    }
    double ns = (double)(hi - lo) * 1e6 / (double)(COST_NHI - COST_NLO) / (512.0 * 608.0);
    char note[96];
    snprintf(note, sizeof note, "%d vs %d quads of 512x608, %s%s", COST_NLO, COST_NHI, what,
             hi <= lo ? " (no difference)" : "");
    cost_row(id, "texfill", "OK", ns, "px", lo, hi, note);
    cs.measured++;
    *ns_out = ns;
    return 1;
}

static void cost_texfill_cases(void) {
    if (!cost_any_selected("texfill", "texfill_") || cs.hung) {
        return;
    }
    C3D_RenderTarget* rt = C3D_RenderTargetCreate(512, 608, GPU_RB_RGBA8, -1);
    if (rt == NULL) {
        PLOG_W("gpuprobe cost: no VRAM for the texfill target: skipped");
        cost_row("texfill_init", "texfill", "SKIP", 0, "px", 0, 0, "target allocation failed");
        cs.skipped++;
        return;
    }
    double ns;
    if (cost_selected("texfill_flat", "texfill") && !cost_fill_row("texfill_flat", cost_flat_time, rt, "no texture", &ns)) {
        cs.hung = 1;
        return;
    }
    for (int f = 0; f < FILL_NFMT && !cs.hung; f++) {
        for (int pl = 0; pl < PL_N && !cs.hung; pl++) {
            char id_lin[56], id_near[56];
            snprintf(id_lin, sizeof id_lin, "texfill_%s_%s_linear", k_fill_fmts[f].name, k_place_name[pl]);
            snprintf(id_near, sizeof id_near, "texfill_%s_%s_nearest", k_fill_fmts[f].name, k_place_name[pl]);
            int nearest_too = k_fill_fmts[f].fmt == GPU_RGB8 || k_fill_fmts[f].fmt == GPU_RGB565;
            int want_lin = cost_selected(id_lin, "texfill");
            int want_near = nearest_too && cost_selected(id_near, "texfill");
            if (!want_lin && !want_near) {
                continue;
            }
            cs.qtm_next = 0;
            C3D_Tex t;
            if (!cost_tex_make(&t, 512, 512, k_fill_fmts[f].fmt, pl)) {
                PLOG_W("gpuprobe cost: texfill %s %s: no room for the texture", k_fill_fmts[f].name, k_place_name[pl]);
                const char* why = pl == PL_QTM ? "no free QTM for the texture" : "texture allocation failed";
                if (want_lin) {
                    cost_row(id_lin, "texfill", "SKIP", 0, "px", 0, 0, why);
                    cs.skipped++;
                }
                if (want_near) {
                    cost_row(id_near, "texfill", "SKIP", 0, "px", 0, 0, why);
                    cs.skipped++;
                }
                continue;
            }
            double res[2] = {-1.0, -1.0};
            cs.fill_tex = &t;
            for (int nf = 0; nf < 2 && !cs.hung; nf++) {
                if (!(nf ? want_near : want_lin)) {
                    continue;
                }
                GPU_TEXTURE_FILTER_PARAM fl = nf ? GPU_NEAREST : GPU_LINEAR;
                C3D_TexSetFilter(&t, fl, fl);
                char what[64];
                snprintf(what, sizeof what, "512x512 %s %s %s", k_fill_fmts[f].name, k_place_name[pl],
                         nf ? "nearest" : "linear");
                if (!cost_fill_row(nf ? id_near : id_lin, cost_fill_time, rt, what, &res[nf])) {
                    cs.hung = 1;
                }
            }
            cs.fill_tex = NULL;
            if (!cs.hung) {
                PLOG_I("gpuprobe cost: texfill 512x512 %s %s ns/px: linear %.3f nearest %.3f", k_fill_fmts[f].name,
                       k_place_name[pl], res[0], res[1]);
                cost_tex_free(&t, pl);
            }
        }
    }
    if (!cs.hung) {
        C3D_RenderTargetDelete(rt);
    }
}

/* ---- the small-draw frames: texture change, state change and list cases ---- */

enum { SM_TEX, SM_STATE, SM_LISTS };
enum { ST_BASE, ST_TEV, ST_UNIF, ST_FIXED };
typedef struct {
    int kind;    /* SM_* */
    int ntex;    /* SM_TEX: textures cycled (draw i uses texture i % ntex) */
    int rebind;  /* SM_TEX: bind the texture before every draw; else once before the first */
    int variant; /* SM_STATE: ST_* */
    int nlists;  /* SM_LISTS: command lists the frame is split into */
} CostSmallArg;

/* One frame of n small quads, then the time of the frame: the next, empty frame's begin has waited. */
static float cost_small_time(C3D_RenderTarget* rt, const void* argp, int n) {
    const CostSmallArg* a = (const CostSmallArg*)argp;
    if (!cost_begin()) {
        return -1.0f;
    }
    C3D_FrameDrawOn(rt);
    int textured = a->kind == SM_TEX;
    cost_common_state(textured);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_SetAttrInfo(&cs.quad_attr);
    C3D_SetBufInfo(&cs.small_buf);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, cs.u_rot0, 1, 0, 0, 0);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, cs.u_rot1, 0, 1, 0, 0);
    C3D_BoolUnifSet(GPU_VERTEX_SHADER, cs.u_vsh, false);
    C3D_BoolUnifSet(GPU_VERTEX_SHADER, cs.u_lit, false);
    cost_tg_bools(7);
    C3D_TexBind(0, textured ? &cs.ctex[0] : NULL);
    int seg = a->kind == SM_LISTS && a->nlists > 1 ? n / a->nlists : 0;
    for (int i = 0; i < n; i++) {
        int odd = i & 1;
        if (textured && a->rebind) {
            C3D_TexBind(0, &cs.ctex[i % a->ntex]);
        }
        if (a->kind == SM_STATE) {
            if (a->variant == ST_TEV) { /* a TEV stage 0 config change every draw */
                C3D_TexEnv* env = C3D_GetTexEnv(0);
                C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, odd ? GPU_PRIMARY_COLOR : GPU_CONSTANT,
                              GPU_PRIMARY_COLOR);
                C3D_TexEnvFunc(env, C3D_Both, odd ? GPU_MODULATE : GPU_REPLACE);
            } else if (a->variant == ST_UNIF) { /* 4 vec4 rows uploaded every draw (the clip matrix rows) */
                for (int r = 0; r < 4; r++) {
                    C3D_FVUnifSet(GPU_VERTEX_SHADER, cs.u_clip + r, (float)((i + r) & 7), 0, 0, 1);
                }
            } else if (a->variant == ST_FIXED) { /* blend + depth + alpha test sent every draw */
                C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, odd ? GPU_SRC_ALPHA : GPU_ONE,
                               odd ? GPU_ONE_MINUS_SRC_ALPHA : GPU_ZERO, odd ? GPU_SRC_ALPHA : GPU_ONE,
                               odd ? GPU_ONE_MINUS_SRC_ALPHA : GPU_ZERO);
                C3D_DepthTest(true, odd ? GPU_LEQUAL : GPU_ALWAYS, GPU_WRITE_ALL);
                C3D_AlphaTest(odd != 0, GPU_GEQUAL, 0);
            }
        }
        C3D_DrawArrays(GPU_TRIANGLE_STRIP, i * 4, 4);
        if (seg > 0 && (i + 1) % seg == 0 && i + 1 < n) {
            C3D_FrameSplit(0); /* FRAMEBUFFER_FLUSH/INVALIDATE, EARLYDEPTH_CLEAR, FINALIZE and one list submit */
        }
    }
    C3D_FrameEnd(0);
    if (!cost_begin()) {
        return -1.0f;
    }
    float ms = C3D_GetDrawingTime();
    C3D_FrameEnd(0);
    return ms;
}

static C3D_RenderTarget* cost_small_target(void) {
    C3D_RenderTarget* rt = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
    if (rt == NULL) {
        PLOG_W("gpuprobe cost: no VRAM for the small-draw target: skipped");
    }
    return rt;
}

/* ---- group texchg: ns per draw of a texture change ---- */

static const struct {
    int size, fmt;
    const char* fname;
} k_chg_sizes[] = {{64, GPU_RGB565, "rgb565"}, {512, GPU_ETC1, "etc1"}}; /* 16 x 512x512 RGB565 would not fit VRAM */
static const char* const k_chg_mode[4] = {"same", "rebind", "alt2", "cyc16"};

static void cost_texchg_cases(void) {
    if (!cost_any_selected("texchg", "texchg_") || cs.hung) {
        return;
    }
    C3D_RenderTarget* rt = cost_small_target();
    if (rt == NULL) {
        cost_row("texchg_init", "texchg", "SKIP", 0, "draw", 0, 0, "target allocation failed");
        cs.skipped++;
        return;
    }
    for (int s = 0; s < 2 && !cs.hung; s++) {
        for (int pl = 0; pl < PL_N && !cs.hung; pl++) {
            char ids[4][56];
            int any = 0;
            for (int m = 0; m < 4; m++) {
                snprintf(ids[m], sizeof ids[m], "texchg_%d_%s_%s", k_chg_sizes[s].size, k_place_name[pl], k_chg_mode[m]);
                any |= cost_selected(ids[m], "texchg");
            }
            if (!any) {
                continue;
            }
            cs.qtm_next = 0;
            cs.nctex = 0;
            while (cs.nctex < SM_NTEX && cost_tex_make(&cs.ctex[cs.nctex], k_chg_sizes[s].size, k_chg_sizes[s].size,
                                                       k_chg_sizes[s].fmt, pl)) {
                cs.nctex++;
            }
            if (cs.nctex < 2) {
                PLOG_W("gpuprobe cost: texchg %d %s: room for %d textures: skipped", k_chg_sizes[s].size,
                       k_place_name[pl], cs.nctex);
                for (int m = 0; m < 4; m++) {
                    if (cost_selected(ids[m], "texchg")) {
                        cost_row(ids[m], "texchg", "SKIP", 0, "draw", 0, 0,
                                 pl == PL_QTM ? "no free QTM for the textures" : "texture allocation failed");
                        cs.skipped++;
                    }
                }
                for (int i = 0; i < cs.nctex; i++) {
                    cost_tex_free(&cs.ctex[i], pl);
                }
                cs.nctex = 0;
                continue;
            }
            cost_make_smalls(k_chg_sizes[s].size);
            double same = -1.0, res[4] = {-1, -1, -1, -1};
            for (int m = 0; m < 4 && !cs.hung; m++) {
                int sel = cost_selected(ids[m], "texchg");
                if (!sel && m != 0) {
                    continue; /* the "same" base is always measured: the others report their difference to it */
                }
                CostSmallArg a = {SM_TEX, m == 2 ? 2 : m == 3 ? cs.nctex : 1, m != 0, 0, 1};
                float lo, hi;
                if (!cost_lohi(cost_small_time, rt, &a, 0, SM_N, &lo, &hi)) {
                    cost_row(ids[m], "texchg", "HANG", 0, "draw", 0, 0, "frame wait timed out");
                    cs.hung = 1;
                    break;
                }
                double ns = (double)(hi - lo) * 1e6 / (double)SM_N;
                res[m] = ns;
                if (m == 0) {
                    same = ns;
                }
                if (!sel) {
                    continue;
                }
                char note[128];
                int nn = snprintf(note, sizeof note, "%d draws of %dx%d px, %dx%d %s %s, %d textures", SM_N, SM_SIDE,
                                  SM_SIDE, k_chg_sizes[s].size, k_chg_sizes[s].size, k_chg_sizes[s].fname,
                                  k_place_name[pl], a.ntex);
                if (m > 0 && same >= 0 && nn > 0 && nn < (int)sizeof note) {
                    snprintf(note + nn, sizeof note - (size_t)nn, "; %+.0f ns vs same", ns - same);
                }
                cost_row(ids[m], "texchg", "OK", ns, "draw", lo, hi, note);
                cs.measured++;
            }
            if (!cs.hung) {
                PLOG_I("gpuprobe cost: texchg %d %s ns/draw: same %.0f rebind %.0f alt2 %.0f cyc16 %.0f",
                       k_chg_sizes[s].size, k_place_name[pl], res[0], res[1], res[2], res[3]);
                for (int i = 0; i < cs.nctex; i++) {
                    cost_tex_free(&cs.ctex[i], pl);
                }
                cs.nctex = 0;
            }
        }
    }
    if (!cs.hung) {
        C3D_RenderTargetDelete(rt);
    }
}

/* ---- groups state and lists: other per-draw costs, and command list ends ---- */

static void cost_state_cases(void) {
    static const char* const st_ids[4] = {"state_base", "state_tev", "state_unif4", "state_fixed"};
    static const char* const st_what[4] = {"no state change", "TEV stage 0 function and source changed every draw",
                                           "4 vec4 uniform rows uploaded every draw",
                                           "blend + depth test + alpha test sent every draw"};
    int want_state = cost_any_selected("state", "state_"), want_lists = cost_any_selected("lists", "lists_");
    if ((!want_state && !want_lists) || cs.hung) {
        return;
    }
    C3D_RenderTarget* rt = cost_small_target();
    if (rt == NULL) {
        cost_row("state_init", "state", "SKIP", 0, "draw", 0, 0, "target allocation failed");
        cs.skipped++;
        return;
    }
    cost_make_smalls(64);
    if (want_state) {
        double base = -1.0;
        for (int v = 0; v < 4 && !cs.hung; v++) {
            int sel = cost_selected(st_ids[v], "state");
            if (!sel && v != 0) {
                continue;
            }
            CostSmallArg a = {SM_STATE, 1, 0, v, 1};
            float lo, hi;
            if (!cost_lohi(cost_small_time, rt, &a, 0, SM_N, &lo, &hi)) {
                cost_row(st_ids[v], "state", "HANG", 0, "draw", 0, 0, "frame wait timed out");
                cs.hung = 1;
                break;
            }
            double ns = (double)(hi - lo) * 1e6 / (double)SM_N;
            if (v == 0) {
                base = ns;
            }
            if (!sel) {
                continue;
            }
            char note[128];
            int nn = snprintf(note, sizeof note, "%d draws of %dx%d px, %s", SM_N, SM_SIDE, SM_SIDE, st_what[v]);
            if (v > 0 && base >= 0 && nn > 0 && nn < (int)sizeof note) {
                snprintf(note + nn, sizeof note - (size_t)nn, "; %+.0f ns vs base", ns - base);
            }
            cost_row(st_ids[v], "state", "OK", ns, "draw", lo, hi, note);
            cs.measured++;
        }
    }
    if (want_lists && !cs.hung) {
        static const int nl[3] = {1, 2, 4};
        static const char* const l_ids[3] = {"lists_1", "lists_2", "lists_4"};
        float best1 = -1.0f;
        for (int i = 0; i < 3 && !cs.hung; i++) {
            int sel = cost_selected(l_ids[i], "lists");
            if (!sel && i != 0) {
                continue;
            }
            CostSmallArg a = {SM_LISTS, 1, 0, 0, nl[i]};
            float best = 1e9f;
            int bad = 0;
            for (int r = 0; r < COST_REPS && !bad; r++) {
                float t = cost_small_time(rt, &a, SM_N);
                if (t < 0) {
                    bad = 1;
                } else {
                    best = t < best ? t : best;
                }
                plat_wd_progress();
            }
            if (bad) {
                cost_row(l_ids[i], "lists", "HANG", 0, "list", 0, 0, "frame wait timed out");
                cs.hung = 1;
                break;
            }
            if (i == 0) {
                best1 = best;
            }
            if (!sel) {
                continue;
            }
            char note[96];
            if (i == 0) {
                snprintf(note, sizeof note, "%d draws in 1 list (the base; lo = hi = the frame time)", SM_N);
                cost_row(l_ids[i], "lists", "OK", 0, "list", best, best, note);
            } else {
                double ns = (double)(best - best1) * 1e6 / (double)(nl[i] - 1);
                snprintf(note, sizeof note, "%d draws in %d lists; ns per extra list end + submit%s", SM_N, nl[i],
                         best <= best1 ? " (no difference)" : "");
                cost_row(l_ids[i], "lists", "OK", ns, "list", best1, best, note);
            }
            cs.measured++;
        }
    }
    if (!cs.hung) {
        C3D_RenderTargetDelete(rt);
    }
}

static void cost_log(int level, const char* text, void* user) {
    (void)user;
    if (level == 0) {
        PLOG_E("%s", text);
    } else if (level == 1) {
        PLOG_W("%s", text);
    } else {
        PLOG_I("%s", text);
    }
}

static int cost_uloc(const char* name) { return shaderInstanceGetUniformLocation(cs.prog.vertexShader, name); }

/* Fills one texture. The CPU never writes VRAM: a VRAM texture is filled in a linear staging buffer and copied
 * in by citro3d (flush + GPU copy). A linear texture is filled in place. */
static void cost_texture_fill(C3D_Tex* t, int in_vram) {
    u32 size = t->size;
    u32* p = in_vram ? linearAlloc(size) : (u32*)t->data;
    if (p == NULL) {
        PLOG_W("gpuprobe cost: no linear memory to stage the VRAM texture");
        return;
    }
    for (u32 k = 0; k < size / 4; k++) {
        p[k] = 0x80402010u * (k | 1u);
    }
    if (in_vram) {
        C3D_TexUpload(t, p);
        linearFree(p);
    } else {
        C3D_TexFlush(t);
    }
    C3D_TexSetFilter(t, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(t, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
}

/* true when a texvram or texlin case of the old table is selected */
static int cost_any_tex_selected(void) {
    for (int s = 0; s < 3; s++) {
        for (int c = 0; c < 2; c++) {
            for (int d = 0; d < 4; d++) {
                for (int m = COST_TEX_VRAM; m <= COST_TEX_LIN; m++) {
                    char id[56];
                    cost_case_id(id, sizeof id, s, c, d, m);
                    if (cost_selected(id, "cost")) {
                        return 1;
                    }
                }
            }
        }
    }
    return 0;
}

/* Runs the whole probe. The result is in the file; cs.hung says the GPU stopped answering. */
static void cost_run(void) {
    memset(&cs, 0, sizeof cs);
    cs.timeout_ms = plat_switch_int("probetimeout", 0);
    if (cs.timeout_ms <= 0) {
        cs.timeout_ms = COST_DEFAULT_TIMEOUT_MS;
    }
    static char only[128];
    cs.only = plat_switch_value("probe", only, sizeof(only)) ? only : NULL;
    int emu = on_emulator();
    FILE* f = fopen(COST_FILE, "w");
    if (f != NULL) {
        fprintf(f, "# gpuprobe=cost (docs/PORT_3DS_60FPS_PATH.md item 0.4), build %s\n", plat_build_string());
        fprintf(f, "# emulator: %d%s\n", emu, emu ? " (the timings mean nothing)" : "");
        fprintf(f, "# px: ns per pixel = (frame of %d quads - frame of %d quads) / %d / (width x height); least of %d\n",
                COST_NHI, COST_NLO, COST_NHI - COST_NLO, COST_REPS);
        fprintf(f, "# vtx: ns per vertex = (frame of %d vertices - empty frame) / %d; zero-area triangles, shader path\n",
                COST_VTX, COST_VTX);
        fprintf(f, "# modes: flat; blend (src alpha); depth (LEQUAL test + write); texvram, texlin (512x512 RGBA8, linear filter)\n");
        fprintf(f, "# group texfill: ns per pixel = (frame of %d quads - frame of %d quads) / %d / (512 x 608); full-target quads of a\n"
                   "#   512x512 texture (random bytes) in vram, lin (linear FCRAM) or qtm (New 3DS extra RAM), RGBA8 target, no depth;\n"
                   "#   nearest filter for rgb8 and rgb565 only; texfill_flat is the untextured reference\n",
                COST_NHI, COST_NLO, COST_NHI - COST_NLO);
        fprintf(f, "# group texchg: ns per draw = (frame of %d draws of %dx%d px - frame of none) / %d; mode same: one texture bound once;\n"
                   "#   rebind: the same texture bound before every draw; alt2: 2 textures alternate; cyc16: up to 16 textures in turn;\n"
                   "#   the note gives the difference to same; 64x64 is rgb565, 512x512 is etc1 (16 of them must fit VRAM)\n",
                SM_N, SM_SIDE, SM_SIDE, SM_N);
        fprintf(f, "# group state: ns per draw = (frame of %d draws of %dx%d px - frame of none) / %d; base: no state change; tev: TEV stage\n"
                   "#   0 changed; unif4: 4 vec4 uniform rows; fixed: blend + depth test + alpha test; the note gives the difference to base\n",
                SM_N, SM_SIDE, SM_SIDE, SM_N);
        fprintf(f, "# group lists: the same %d draws split into 1, 2 and 4 command lists with C3D_FrameSplit; ns per extra list =\n"
                   "#   (frame of k lists - frame of 1 list) / (k - 1): FRAMEBUFFER_FLUSH + INVALIDATE + EARLYDEPTH_CLEAR + FINALIZE and one\n"
                   "#   GX_ProcessCommandList submit (plus whatever citro3d re-sends after a split)\n",
                SM_N);
        fprintf(f, "%-40s %-7s %-6s %10s %-4s %9s %9s  %s\n", "case", "group", "result", "ns", "unit", "lo_ms", "hi_ms",
                "note");
        fclose(f);
    }
    gpureset_startup(500, cost_log, NULL);
    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE)) {
        PLOG_E("gpuprobe cost: citro3d init failed");
        cost_row("init", "cost", "ERR", 0, "px", 0, 0, "C3D_Init failed");
        return;
    }
    cs.dvlb = DVLB_ParseFile((u32*)gx_shbin, gx_shbin_size);
    shaderProgramInit(&cs.prog);
    shaderProgramSetVsh(&cs.prog, &cs.dvlb->DVLE[0]);
    cs.u_rot0 = cost_uloc("rot0");
    cs.u_rot1 = cost_uloc("rot1");
    cs.u_vsh = cost_uloc("vsh");
    cs.u_clip = cost_uloc("clip");
    cs.u_texsel = cost_uloc("texsel");
    cs.u_vscale = cost_uloc("vscale");
    cs.u_clrmix = cost_uloc("clrmix");
    cs.u_matclr = cost_uloc("matclr");
    cs.u_lit = cost_uloc("lit");
    cs.u_tg[0] = cost_uloc("tg0");
    cs.u_tg[1] = cost_uloc("tg1");
    cs.u_tg[2] = cost_uloc("tg2");
    cs.u_eyerow = cost_uloc("eyerow");
    cs.u_nrmrow = cost_uloc("nrmrow");
    cs.u_amb = cost_uloc("amb");
    cs.u_dmode = cost_uloc("dmode");
    cs.u_amode = cost_uloc("amode");
    cs.u_lpos = cost_uloc("lpos");
    cs.u_ldir = cost_uloc("ldir");
    cs.u_lcol = cost_uloc("lcol");
    cs.u_lka = cost_uloc("lka");
    cs.u_lkk = cost_uloc("lkk");
    cs.u_lcount = cost_uloc("lcount");
    cs.u_lsel = cost_uloc("lsel");
    cs.u_ambmix = cost_uloc("ambmix");
    if (cs.u_rot0 < 0 || cs.u_rot1 < 0 || cs.u_vsh < 0 || cs.u_lit < 0 || cs.u_clip < 0 || cs.u_lcount < 0 ||
        cs.u_lpos < 0 || cs.u_texsel < 0 || cs.u_eyerow < 0 || cs.u_nrmrow < 0) {
        PLOG_E("gpuprobe cost: the shader lacks a uniform the probe sets");
        cost_row("init", "cost", "ERR", 0, "px", 0, 0, "shader uniforms missing");
        shaderProgramFree(&cs.prog);
        DVLB_Free(cs.dvlb);
        C3D_Fini();
        return;
    }

    cs.m_clip = cs.m_vscale = cs.m_clrmix = cs.m_matclr = cs.m_texrow = -1;
    cs.dvlb_min = DVLB_ParseFile((u32*)probe_min_shbin, probe_min_shbin_size);
    if (cs.dvlb_min != NULL) {
        shaderProgramInit(&cs.prog_min);
        shaderProgramSetVsh(&cs.prog_min, &cs.dvlb_min->DVLE[0]);
        cs.m_clip = shaderInstanceGetUniformLocation(cs.prog_min.vertexShader, "clip");
        cs.m_vscale = shaderInstanceGetUniformLocation(cs.prog_min.vertexShader, "vscale");
        cs.m_clrmix = shaderInstanceGetUniformLocation(cs.prog_min.vertexShader, "clrmix");
        cs.m_matclr = shaderInstanceGetUniformLocation(cs.prog_min.vertexShader, "matclr");
        cs.m_texrow = shaderInstanceGetUniformLocation(cs.prog_min.vertexShader, "texrow");
    }
    AttrInfo_Init(&cs.quad_attr);
    AttrInfo_AddLoader(&cs.quad_attr, 0, GPU_FLOAT, 4);
    AttrInfo_AddLoader(&cs.quad_attr, 1, GPU_UNSIGNED_BYTE, 4);
    AttrInfo_AddLoader(&cs.quad_attr, 2, GPU_FLOAT, 2);
    AttrInfo_AddLoader(&cs.quad_attr, 3, GPU_FLOAT, 2);
    AttrInfo_AddLoader(&cs.quad_attr, 4, GPU_FLOAT, 2);
    AttrInfo_Init(&cs.tri_attr);
    AttrInfo_AddLoader(&cs.tri_attr, 0, GPU_FLOAT, 3);
    AttrInfo_AddLoader(&cs.tri_attr, 1, GPU_UNSIGNED_BYTE, 4);
    AttrInfo_AddLoader(&cs.tri_attr, 5, GPU_FLOAT, 3);
    AttrInfo_AddFixed(&cs.tri_attr, 2);
    AttrInfo_AddFixed(&cs.tri_attr, 3);
    AttrInfo_AddFixed(&cs.tri_attr, 4);

    cs.quads = linearAlloc(COST_NHI * 4 * sizeof(CostQuadVtx));
    cs.tris = linearAlloc(COST_VTX * sizeof(CostTriVtx));
    if (cs.quads == NULL) {
        PLOG_E("gpuprobe cost: no linear memory for the quads");
        cost_row("init", "cost", "ERR", 0, "px", 0, 0, "no linear memory for the quads");
    } else {
        cost_make_quads();
        BufInfo_Init(&cs.quad_buf);
        BufInfo_Add(&cs.quad_buf, cs.quads, sizeof(CostQuadVtx), 5, 0x43210);
        if (cs.tris != NULL) {
            cost_make_tris();
            BufInfo_Init(&cs.tri_buf);
            BufInfo_Add(&cs.tri_buf, cs.tris, sizeof(CostTriVtx), 3, 0x210);
        } else {
            PLOG_W("gpuprobe cost: no linear memory for %d vertices: the vertex cases are skipped", COST_VTX);
        }
        /* pass 1: the modes with no texture bound */
        cost_quad_pass(COST_FLAT, COST_DEPTH);
        /* the vertex cases before the textured ones: a failure in the textured cases keeps these rows */
        cost_vertex_cases();
        /* the texture format, texture change, state and list cases (before the old textured pass) */
        if (!cs.hung && (cost_any_selected("texfill", "texfill_") || cost_any_selected("texchg", "texchg_") ||
                         cost_any_selected("state", "state_") || cost_any_selected("lists", "lists_"))) {
            if (cost_new_init()) {
                cost_texfill_cases();
                cost_texchg_cases();
                cost_state_cases();
                if (!cs.hung) {
                    cost_new_free();
                }
            } else {
                cost_row("texfill_init", "texfill", "SKIP", 0, "px", 0, 0, "no linear memory for the staging buffer");
                cs.skipped++;
            }
        }
        /* pass 2: the two texture sources (a texture is bound only from here on) */
        if (!cs.hung && cost_any_tex_selected()) {
            cs.have_tex_vram = C3D_TexInitVRAM(&cs.tex_vram, COST_TEX_W, COST_TEX_H, GPU_RGBA8);
            cs.have_tex_lin = C3D_TexInit(&cs.tex_lin, COST_TEX_W, COST_TEX_H, GPU_RGBA8);
            if (!cs.have_tex_vram) {
                PLOG_W("gpuprobe cost: no VRAM for the %dx%d texture: texvram cases skipped", COST_TEX_W, COST_TEX_H);
            } else {
                cost_texture_fill(&cs.tex_vram, 1);
            }
            if (!cs.have_tex_lin) {
                PLOG_W("gpuprobe cost: no memory for the %dx%d linear texture: texlin cases skipped", COST_TEX_W,
                       COST_TEX_H);
            } else {
                cost_texture_fill(&cs.tex_lin, 0);
            }
            cost_quad_pass(COST_TEX_VRAM, COST_TEX_LIN);
            if (!cs.hung) {
                if (cs.have_tex_vram) {
                    C3D_TexDelete(&cs.tex_vram);
                }
                if (cs.have_tex_lin) {
                    C3D_TexDelete(&cs.tex_lin);
                }
            }
        }
    }
    /* the vertex cases that may hang the GPU (QTM buffer, the new shader) come last of all */
    if (!cs.hung && cs.quads != NULL) {
        cost_vertex_extra();
    }
    if (!cs.hung) { /* a hung GPU may still read these: they stay allocated then, the process ends soon */
        if (cs.quads != NULL) {
            linearFree(cs.quads);
        }
        if (cs.tris != NULL) {
            linearFree(cs.tris);
        }
        if (cs.dvlb_min != NULL) {
            shaderProgramFree(&cs.prog_min);
            DVLB_Free(cs.dvlb_min);
        }
        shaderProgramFree(&cs.prog);
        DVLB_Free(cs.dvlb);
        C3D_Fini();
    }
}

static void idle_loop(void) __attribute__((noreturn));
static void idle_loop(void) {
    while (aptMainLoop()) {
        plat_wd_progress();
        plat_devupdate_frame(); /* pauses for an update and leaves for a relaunch */
        hidScanInput();
        if (hidKeysDown() & KEY_START) {
            break;
        }
        gspWaitForVBlank();
    }
    plat_exit_now(PLAT_EXIT_TOOL_MODE, PLAT_EXIT_RESTART, PLAT_EXIT_T_NONE, 0, NULL); /* the probe lists may be in flight: reset (guarded) */
}

void plat_gpuprobe_mode_run(void) {
    s_mode = 1;
    PLOG_I("gpuprobe mode: the game does not start; switches \"%s\"", plat_switches_text());
    plat_set_phase("gpuprobe");
    gfxInitDefault();
    char mode[16];
    if (plat_switch_value("gpuprobe", mode, sizeof mode) && strcmp(mode, "cost") == 0) {
        show("Running the PICA cost probe...", "(about a minute)");
        plat_wd_hold(1);
        cost_run();
        plat_wd_hold(0);
        PLOG_I("GPUPROBE COST DONE: %d measured, %d skipped%s; file %s", cs.measured, cs.skipped,
               cs.hung ? ", the GPU hung (probe stopped)" : "", COST_FILE);
        char c1[64], c2[96];
        snprintf(c1, sizeof c1, "GPUPROBE COST DONE: %d measured, %d skipped%s", cs.measured, cs.skipped,
                 cs.hung ? ", HUNG" : "");
        snprintf(c2, sizeof c2, "files get @/gpuprobe_cost.txt");
        show(c1, c2);
        idle_loop();
    }
    show("Running the probe...", "(the GPU hangs on purpose)");

    GpuProbeConfig pc;
    memset(&pc, 0, sizeof(pc));
    pc.dir = PROBE_DIR;
    pc.timeout_ms = plat_switch_int("probetimeout", 0);
    char only[128];
    pc.only = plat_switch_value("probe", only, sizeof(only)) ? only : NULL;
    pc.fresh = plat_switch_has("probefresh") != 0;
    pc.selftest = plat_switch_has("probeselftest") != 0;
    pc.no_dangerous = plat_switch_has("probesafe") != 0;
    pc.emulator = on_emulator();
    pc.log = probe_log;
    pc.tile_ref = tile_ref;
    qtm_for_probe(&pc);

    plat_wd_hold(1); /* a hung case makes no frames */
    GpuProbeSummary ps;
    memset(&ps, 0, sizeof(ps));
    int bad = gpuprobe_run(&pc, &ps);
    plat_wd_hold(0);
    PLOG_I("GPUPROBE DONE: %d OK, %d not OK (%d WRONG, %d HANG, %d FAULT, %d ERR, %d SKIP; %d of %d cases from the journal)",
           ps.ok, bad, ps.wrong, ps.hang, ps.fault, ps.err, ps.skip, ps.cached, ps.total);

    char l1[64], l2[96];
    snprintf(l1, sizeof l1, "GPUPROBE DONE: %d OK, %d not OK", ps.ok, bad);
    snprintf(l2, sizeof l2, "files get @/gpuprobe.txt");
    show(l1, l2);
    idle_loop();
}
