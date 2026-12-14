/* Pose draw cost counters (switch posecnt=1, Debug mode only): docs/archive/PORT_3DS_CORESPLIT.md, "Downstream of pose
 * evaluation". Game thread only (the pose draw runs on it; gximmfl implies gxthread=0). */
#include <stdint.h>
#include <string.h>

#include "plat/plat.h"
#include "port3ds/gamepar.h"

int port_pc_on;
int port_pc_abl;

static u64 s_t[PC_NSLOT];
static u32 s_c[PC_NSLOT];
static u64 s_n[PCN_NSLOT];
static u32 s_frames;

static const char* const s_tn[PC_NSLOT] = {
    "_animPoseDrawMtx total", "  dispProc walk (top call)", "    node matrix push (pushGXModelMtx)", "    renderProc total",
    "      renderProc: matrix block (view concat, inverse-transpose, GXLoad*Mtx)", "      renderProc: material block (per draw)",
    "      renderProc: vertex layout (npcmemo)", "      nanimDraw total (incl. checks)", "        nobj_draw total",
    "          widen tuples", "          gx_draw_indexed_fl total", "            gx_imm_convert_plan", "      GX fallback loops",
    "  DCFlushRange + GXInvalidateVtxCache", "animPoseMain evaluation (camDraw window, not ablated)", "        material: light (MTXMultVec, mapSetMaterialLight)",
    "        material: texture (animSetMaterial_Texture)", "        material: last-stage blend and fog", "        material: TEV (mapSetMaterialTev)",
    "      paper texture block (typeFlags)"};
static const char* const s_nn[PCN_NSLOT] = {"_animPoseDrawMtx calls", "  of them reaching dispProc", "dispProc groups walked",
                                            "  groups visible", "renderProc calls (shape)", "shape draws", "  with material block",
                                            "  drawn native (nanim)", "  drawn through GX loops", "GX draw calls (fans)",
                                            "GX vertices of the fans", "nanim unique vertices", "nanim indices",
                                            "animPoseMain calls", "  inside camDraw window"};

u64 port_pc_ticks(void) { return plat_ticks(); }

void port_pc_add(int slot, u64 t0) {
    s_t[slot] += plat_ticks() - t0;
    s_c[slot]++;
}

void port_pc_count(int id, u32 n) { s_n[id] += n; }

void port_pc_frame(u32 frame) {
    if (port_pc_on <= 0) {
        return;
    }
    s_frames++;
    if (frame % 60 != 1 || s_frames < 2) {
        return;
    }
    const u32 f = s_frames;
    const u64 tpu = PLAT_TICKS_PER_SEC / 1000000u;
    PLOG_I("[POSECOST] frame %lu abl %d, per frame over %lu frames:", (unsigned long)frame, port_pc_abl, (unsigned long)f);
    for (int i = 0; i < PC_NSLOT; i++) {
        PLOG_I("[POSECOST] time %-70s %7lu us  %6lu calls", s_tn[i], (unsigned long)(s_t[i] / tpu / f),
               (unsigned long)(s_c[i] / f));
    }
    for (int i = 0; i < PCN_NSLOT; i++) {
        PLOG_I("[POSECOST] count %-40s %7lu", s_nn[i], (unsigned long)(s_n[i] / f));
    }
    memset(s_t, 0, sizeof(s_t));
    memset(s_c, 0, sizeof(s_c));
    memset(s_n, 0, sizeof(s_n));
    s_frames = 0;
}
