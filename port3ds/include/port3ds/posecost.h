#ifndef PORT3DS_POSECOST_H
#define PORT3DS_POSECOST_H
#include <stdint.h>
/* ---- Pose draw cost (Debug mode only; port3ds/game/posecost.c; docs/archive/PORT_3DS_CORESPLIT.md "Downstream of pose
 * evaluation") ----
 * Switch posecnt=1: per-frame call counts and tick sums for the blocks of the pose draw (animdrv.c
 * _animPoseDrawMtx, dispProc, renderProc, nanimDraw; gx_nobj.c, gx_draw.c gx_draw_indexed_fl), logged every 60 frames
 * as [POSECOST] lines. ablate=pc_disp,pc_mtx,pc_mat,pc_nat,pc_idx,pc_flush leave the named block out.
 * Off: one load and branch per site. */
enum { PC_POSE, PC_DISP, PC_NODE, PC_RP, PC_RPMTX, PC_RPMAT, PC_RPLAY, PC_NANIM, PC_NOBJ, PC_WIDEN, PC_IDXFL, PC_CONV, PC_GXLOOP,
       PC_FLUSH, PC_POSEMAIN, PC_LIGHTT, PC_TEXT, PC_BLENDT, PC_TEVT, PC_PTYPET, PC_NSLOT };
enum { PCN_POSEDRAW, PCN_POSEDISP, PCN_GROUPS, PCN_GROUPSVIS, PCN_RPCALL, PCN_DRAWS, PCN_DRAWSMAT, PCN_NATIVE, PCN_GXFALL,
       PCN_DRAWCALLS, PCN_GXVERTS, PCN_NVERTS, PCN_NIDX, PCN_POSEMAIN, PCN_POSEMAINCAM, PCN_NSLOT };
enum { PCA_DISP = 1, PCA_MTX = 2, PCA_MAT = 4, PCA_NAT = 16, PCA_IDX = 32, PCA_FLUSH = 64, PCA_LIGHT = 128, PCA_TEX = 256, PCA_BLEND = 512, PCA_TEV = 1024, PCA_PTYPE = 2048,
       PCA_LAYOUT = 4096, PCA_FAN = 8192 }; /* S12: parts of the material block, the paper-texture block, the layout, the fan loops */
extern int port_pc_on;  /* 0 off, 1 on (read with the ablation switch) */
extern int port_pc_abl; /* PCA_ bits */
uint64_t port_pc_ticks(void);
void port_pc_add(int slot, uint64_t t0);
void port_pc_count(int id, uint32_t n);
void port_pc_frame(uint32_t frame);
#define PC_T() (port_pc_on > 0 ? port_pc_ticks() : 0)
#define PC_ADD(slot, t0) do { if (port_pc_on > 0) port_pc_add((slot), (t0)); } while (0)
#define PC_N(id, n) do { if (port_pc_on > 0) port_pc_count((id), (n)); } while (0)
#define PC_ABL(bit) (port_pc_abl & (bit))
#endif
