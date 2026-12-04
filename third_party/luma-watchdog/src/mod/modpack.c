/* Host tool: wraps a linked module image into a .ctrdkmod file (GPLv3, part of the ctrdk-loader modification of Luma3DS).
   modpack out.ctrdkmod id version base code.bin ram_bytes init_off tick_off idle_off tick_us idle_us
   (an offset of "none" or -1 = not provided). No patches: the two modules shipped here have none. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ctrdk_mod.h"

static uint32_t off(const char *s) { return (!strcmp(s, "none") || !strcmp(s, "-1")) ? CTRDK_MOD_NONE : (uint32_t)strtoul(s, 0, 0); }

int main(int argc, char **argv)
{
    if(argc != 12) { fprintf(stderr, "usage: modpack out id version base code.bin ram init tick idle tick_us idle_us\n"); return 2; }
    static uint8_t code[CTRDK_MOD_MAX_CODE], out[CTRDK_MOD_MAX_CODE + 4096];
    FILE *f = fopen(argv[5], "rb");
    if(!f) { perror(argv[5]); return 1; }
    uint32_t n = (uint32_t)fread(code, 1, sizeof(code), f);
    fclose(f);
    while(n & 3) code[n++] = 0;
    CtrdkModBuild b;
    memset(&b, 0, sizeof(b));
    b.id = (uint32_t)strtoul(argv[2], 0, 0);
    b.version = (uint32_t)strtoul(argv[3], 0, 0);
    b.load_addr = (uint32_t)strtoul(argv[4], 0, 0);
    b.code = code;
    b.code_size = n;
    b.ram_bytes = (uint32_t)strtoul(argv[6], 0, 0);
    b.entry_init = off(argv[7]);
    b.entry_tick = off(argv[8]);
    b.entry_idle = off(argv[9]);
    b.tick_budget_us = (uint32_t)strtoul(argv[10], 0, 0);
    b.idle_budget_us = (uint32_t)strtoul(argv[11], 0, 0);
    uint32_t total = ctrdkModBuildFile(out, sizeof(out), &b);
    CtrdkModInfo mi;
    int e = total ? ctrdkModParse(out, total, &mi) : CTRDK_E_SIZE;
    if(e == CTRDK_E_OK) e = ctrdkModCheckSlot(&mi);
    if(e != CTRDK_E_OK) { fprintf(stderr, "modpack: the module would be refused by the loader: %s\n", ctrdkErrName(e)); return 1; }
    f = fopen(argv[1], "wb");
    if(!f || fwrite(out, 1, total, f) != total) { perror(argv[1]); return 1; }
    fclose(f);
    printf("modpack: %s: %u bytes, id %s, code %u, ram %u\n", argv[1], total, argv[2], n, b.ram_bytes);
    return 0;
}
