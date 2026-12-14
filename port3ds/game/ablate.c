/* Ablation switch (Debug mode only): ablate=a,b,c leaves the named blocks of the game thread out, to bound what they
 * cost in a build (docs/PORT_3DS_60FPS_PATH.md, "LTO ablation bounds"). Measurement runs only: game state and the
 * picture change. Names are in port3ds/include/port3ds/gamepar.h. gxwords and poseeval are the core-split S1 bounds. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "plat/plat.h"
#include "port3ds/gamepar.h"

extern const char* const port_gt_name[GT_NSLOT];
extern const char* const port_gt_name2[GT2_NSLOT];

int port_abl_on = -1;
int port_abl_gxw;  /* ablate=gxwords: the GX words side returns early (docs/archive/PORT_3DS_CORESPLIT.md, S1) */
int port_abl_nmapw; /* ablate=nmapw (1) / nmapwc (3): warm native-part batch opens skip ens/vsh/rows (and the class marks) */
int port_abl_shvol; /* ablate=shvol (1: no volume passes) / shvols (2: list calls only, no setters) */
int port_abl_ui2d; /* ablate=ui2d: 4-vertex GX_QUADS (2D sprites, glyphs) are not drawn; their setters stay (stage 10 bound) */
int port_abl_pose; /* ablate=poseeval: animPoseMain does nothing inside the camDraw window */
int port_abl_nmapgx; /* ablate=nmapfmt / nmapdyn / nmapgx: nmap parts that fall back to GX for `format` (1) / `dyn` (2) are not drawn */
unsigned port_abl_cbm;
unsigned port_abl_npc;
int port_abl_npc_pc; /* ablate=cb_*: bit set of ABLCB_* */
static u64 s_gt;
static u64 s_gt2;
static int s_cball;
static u32 s_cb[16];
static int s_ncb;

int port_abl_probe(void) {
    char buf[256];
    port_abl_on = 0;
    port_pc_on = plat_debug() && plat_switch_int("posecnt", 0) != 0;
    if (!plat_debug() || plat_switch_value("ablate", buf, sizeof(buf)) <= 0) {
        return 0;
    }
    for (char* tok = strtok(buf, ","); tok != NULL; tok = strtok(NULL, ",")) {
        int hit = 0;
        if (strcmp(tok, "cball") == 0) {
            s_cball = hit = 1;
        } else if (strncmp(tok, "cb_", 3) == 0) {
            static const struct { const char* n; unsigned bit; } cbn[] = {{"cb_shadow", ABLCB_SHADOW}, {"cb_npc", ABLCB_NPC},
                {"cb_map", ABLCB_MAP}, {"cb_mario", ABLCB_MARIO}, {"cb_party", ABLCB_PARTY}, {"cb_mobj", ABLCB_MOBJ},
                {"cb_win", ABLCB_WIN}, {"cb_icon", ABLCB_ICON}};
            for (unsigned i = 0; i < sizeof(cbn) / sizeof(cbn[0]); i++) {
                if (strcmp(tok, cbn[i].n) == 0) {
                    port_abl_cbm |= cbn[i].bit;
                    hit = 1;
                }
            }
        } else if (strncmp(tok, "npc_", 4) == 0) {
            static const struct { const char* n; unsigned npc; int pc; } nn[] = {{"npc_pose", NPCA_POSE, 0}, {"npc_mtx", NPCA_MTX, 0},
                {"npc_rmtx", 0, PCA_MTX}, {"npc_mat", 0, PCA_MAT}, {"npc_nat", 0, PCA_NAT}, {"npc_disp", 0, PCA_DISP}};
            for (unsigned i = 0; i < sizeof(nn) / sizeof(nn[0]); i++) {
                if (strcmp(tok, nn[i].n) == 0) {
                    port_abl_npc |= nn[i].npc;
                    port_abl_npc_pc |= nn[i].pc;
                    hit = 1;
                }
            }
        } else if (strcmp(tok, "gxwords") == 0) {
            port_abl_gxw = hit = 1;
        } else if (strcmp(tok, "nmapfmt") == 0) {
            port_abl_nmapgx |= 1;
            hit = 1;
        } else if (strcmp(tok, "nmapdyn") == 0) {
            port_abl_nmapgx |= 2;
            hit = 1;
        } else if (strcmp(tok, "nmapgx") == 0) {
            port_abl_nmapgx |= 3;
            hit = 1;
        } else if (strcmp(tok, "nmapw") == 0) {
            port_abl_nmapw |= 1;
            hit = 1;
        } else if (strcmp(tok, "nmapvr") == 0) {
            port_abl_nmapw |= 5; /* S10: warm native parts skip only vsh_state and the uniform rows (ens and checks run) */
            hit = 1;
        } else if (strcmp(tok, "nmapwc") == 0) {
            port_abl_nmapw |= 3;
            hit = 1;
        } else if (strcmp(tok, "shvol") == 0) {
            port_abl_shvol |= 1;
            hit = 1;
        } else if (strcmp(tok, "shvols") == 0) {
            port_abl_shvol |= 2;
            hit = 1;
        } else if (strcmp(tok, "ui2d") == 0) {
            port_abl_ui2d = hit = 1;
        } else if (strcmp(tok, "poseeval") == 0) {
            port_abl_pose = hit = 1;
        } else if (strncmp(tok, "pc_", 3) == 0) {
            static const struct { const char* n; int bit; } pc[] = {{"pc_disp", PCA_DISP}, {"pc_mtx", PCA_MTX}, {"pc_mat", PCA_MAT},
                {"pc_nat", PCA_NAT}, {"pc_idx", PCA_IDX}, {"pc_flush", PCA_FLUSH}, {"pc_light", PCA_LIGHT}, {"pc_tex", PCA_TEX},
                {"pc_blend", PCA_BLEND}, {"pc_tev", PCA_TEV}, {"pc_ptype", PCA_PTYPE}, {"pc_layout", PCA_LAYOUT}, {"pc_fan", PCA_FAN}};
            for (unsigned i = 0; i < sizeof(pc) / sizeof(pc[0]); i++) {
                if (strcmp(tok, pc[i].n) == 0) {
                    port_pc_abl |= pc[i].bit;
                    hit = 1;
                }
            }
        } else if (strncmp(tok, "cb:", 3) == 0 && s_ncb < 16) {
            s_cb[s_ncb++] = (u32)strtoul(tok + 3, NULL, 16) & ~1u; /* thumb bit */
            hit = 1;
        }
        for (int i = 0; !hit && i < GT_NSLOT; i++) {
            if (strcmp(tok, port_gt_name[i]) == 0) {
                s_gt |= 1ull << i;
                hit = 1;
            }
        }
        for (int i = 0; !hit && i < GT2_NSLOT; i++) {
            if (strcmp(tok, port_gt_name2[i]) == 0) {
                s_gt2 |= 1ull << i;
                hit = 1;
            }
        }
        PLOG_I("ablate: %s %s", tok, hit ? "skipped" : "UNKNOWN");
    }
    port_abl_on = 1;
    return 1;
}

int port_abl_test(int kind, int id) {
    if (port_abl_on < 0) {
        port_abl_probe();
        if (port_abl_on == 0) {
            return 0;
        }
    }
    return (int)(((kind == 0 ? s_gt : s_gt2) >> id) & 1);
}

int port_abl_cb_skip(const void* callback) {
    if (port_abl_on < 0) {
        port_abl_probe();
    }
    if (port_abl_on <= 0) {
        return 0;
    }
    if (s_cball) {
        return 1;
    }
    u32 a = (u32)(uintptr_t)callback & ~1u;
    for (int i = 0; i < s_ncb; i++) {
        if (s_cb[i] == a) {
            return 1;
        }
    }
    return 0;
}
