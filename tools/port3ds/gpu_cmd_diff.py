#!/usr/bin/env python3
"""Decode and compare PICA200 command lists dumped by the port (plat/gpudump.c).

The dumps are written to sdmc:/3ds/ttyd/gpuhang/ by
  - the GPU hang dump (first 2 s fence timeout):  hang_f<frame>_r<seq>.bin / .txt
  - the switch gpudump=N (console or Azahar):     dump_f<N>_r<seq>[_p<k>].bin / .txt
Fetch from the console with:  libs/ctr-devkit/devupdate/devupdate.py --ip $N3DS_IP files get @/gpuhang/<name> -o <file>
(`files ls @/gpuhang` lists them). In an Azahar session the files are under the session's sdmc/3ds/ttyd/gpuhang/.

A list is little-endian u32 words. Each command is: first parameter word, header word, then `extra`
more parameter words, padded to an even word count.
  header: bits 0-15 register id, 16-19 byte mask, 20-27 extra parameter count, 31 consecutive writes
  (parameter k goes to register id + k).

Usage:
  gpu_cmd_diff.py dump.bin                    decode, print findings
  gpu_cmd_diff.py a.bin b.bin [-n 20]         compare two lists (e.g. console hang vs Azahar frame)
  options: --full (print every command), --addr (compare address registers too; by default their values
  are masked because the console and the emulator allocate different addresses), -n N (differences shown)
  gpu_cmd_diff.py --self-test                 test every rule on built lists
  gpu_cmd_diff.py --probe-dir DIR             check the lists the gpuprobe saved (one line per case)

Rules at each draw trigger (see rule_checks), tagged in the output:
  [documented]  empty scissor or viewport registers, a draw with NUMVERTICES 0, a texture base not aligned for its
                format (RGB565), a vertex shader output written in part (not .xyzw) or never written. From the
                project docs; Azahar accepts all of them.
  [probe]       rules confirmed on the New 3DS by the gpuprobe (docs/archive/PORT_3DS_GPU_RULES.md). None yet: see
                PROBE_RULES and TEX_ALIGN_PROBE.
  [structure]   the loader and draw registers against each other and against citro3d's own sequences: input
                counts (VSH_INPUTBUFFER_CONFIG, VSH_NUM_ATTR, ATTRIBBUFFERS_FORMAT_HIGH) that differ, a buffer
                stride of 0 or smaller than its attributes laid out as the loader aligns them, an attribute loaded
                twice, loaded and fixed, or neither, a draw trigger in configuration mode (START_DRAW_FUNC0), a
                16-bit index buffer at an odd offset, a geometry-primitive draw without GEOSTAGE_CONFIG bit 8 or
                with an index count not a multiple of 3, no VTX_FUNC between two draws, a fixed-attribute write of
                other than 3 words, an immediate-mode submission of partial vertices, a non-finite float uniform
                or fixed attribute. Not confirmed as hangs; states the PICA has no defined behaviour for.

Hardware pitfall rules (docs/PORT_3DS_60FPS_PATH.md item 1.5): [structure] an attribute buffer whose CONFIG2 stride
differs from the sum of its attribute sizes (padding entries included), two MOVA in a row, a command list over the 2 MiB
buffer, a GX_MemoryFill in the hang .txt's GX ring (gx lines) that fills only a depth buffer; [documented] a vertex
shader output component not written exactly once on every path (IFU / IFC arms, JMPC / JMPU, CALLs; a write in a LOOP is
reported). The shader rules need the shader code: the list's own upload, --shader LIST, or --shbin FILE.shbin.
Source lint of the fill / clear callers: tools/port3ds/lint_pica.py.

Memory dump (gpudump.c writes <stem>.mem and <stem>.txt beside <stem>.bin; both are found automatically, or named
with --mem / --txt): with it every draw is also checked against the bytes the GPU reads.
  [data]   a vertex index (or first + count of a DRAWARRAYS) that reaches past the end of an attribute buffer (stride x
           vertices over the vertex arena size, or the linearGetSize of a stream segment), an attribute or index
           buffer in no dumped region, a vertex layout wider than its stride, NUMVERTICES not a multiple of 3 for a
           triangle draw, float attributes of the fetched vertices that are NaN or infinite.
  [limit]  texture size below 8 or above 1024, not a power of two, a texture (all its mip levels) that runs past the
           end of the linear heap or VRAM.
  [guess]  texture base not 128-byte aligned (any format; the real rule is unknown until the probe says).
--draws prints one line per draw trigger: its number (0-based; gpudrawcut and gpudrawskip use the same number), the
vertex count, the index range, each attribute buffer's span against its allocation, and the textures bound.

Several lists (gpudump.c, switch gpudump=N or the hang dump): under gxone=1 gxchunk=1 the draws are in chunk runs
submitted as command lists of their own, so the .bin holds every list of the record in the order the GPU runs them
(earlier citro3d splits and chunk runs, then the head list; a chunk a list calls with CMDBUF_JUMP1 is spliced in after
the call). The .txt has lists=, binwords= and one piece<i>= line per list or called chunk (its first word in the .bin);
findings and --draws then name the list. A .bin from before this format is one list and decodes as before.

Findings flagged as invalid: unknown register, register span past the register file, byte mask 0, nonzero
padding word, list ends inside a command, an address outside linear memory (0x20000000-0x30000000 physical)
and VRAM (0x18000000-0x18600000), a misaligned buffer address (attribute buffers 16 bytes, others 8), an
index or attribute offset that leaves the buffer region, texture dimension 0 or beyond 1024.
"""
import argparse
import difflib
import os
import struct
import sys

REG_NAMES = {
    0x0000: "0000", 0x0001: "0001", 0x0002: "0002", 0x0003: "0003", 0x0004: "0004", 0x0005: "0005", 0x0006: "0006",
    0x0007: "0007", 0x0008: "0008", 0x0009: "0009", 0x000A: "000A", 0x000B: "000B", 0x000C: "000C", 0x000D: "000D",
    0x000E: "000E", 0x000F: "000F", 0x0010: "FINALIZE", 0x0011: "0011", 0x0012: "0012", 0x0013: "0013",
    0x0014: "0014", 0x0015: "0015", 0x0016: "0016", 0x0017: "0017", 0x0018: "0018", 0x0019: "0019", 0x001A: "001A",
    0x001B: "001B", 0x001C: "001C", 0x001D: "001D", 0x001E: "001E", 0x001F: "001F", 0x0020: "0020", 0x0021: "0021",
    0x0022: "0022", 0x0023: "0023", 0x0024: "0024", 0x0025: "0025", 0x0026: "0026", 0x0027: "0027", 0x0028: "0028",
    0x0029: "0029", 0x002A: "002A", 0x002B: "002B", 0x002C: "002C", 0x002D: "002D", 0x002E: "002E", 0x002F: "002F",
    0x0030: "0030", 0x0031: "0031", 0x0032: "0032", 0x0033: "0033", 0x0034: "0034", 0x0035: "0035", 0x0036: "0036",
    0x0037: "0037", 0x0038: "0038", 0x0039: "0039", 0x003A: "003A", 0x003B: "003B", 0x003C: "003C", 0x003D: "003D",
    0x003E: "003E", 0x003F: "003F", 0x0040: "FACECULLING_CONFIG", 0x0041: "VIEWPORT_WIDTH", 0x0042: "VIEWPORT_INVW",
    0x0043: "VIEWPORT_HEIGHT", 0x0044: "VIEWPORT_INVH", 0x0045: "0045", 0x0046: "0046", 0x0047: "FRAGOP_CLIP",
    0x0048: "FRAGOP_CLIP_DATA0", 0x0049: "FRAGOP_CLIP_DATA1", 0x004A: "FRAGOP_CLIP_DATA2",
    0x004B: "FRAGOP_CLIP_DATA3", 0x004C: "004C", 0x004D: "DEPTHMAP_SCALE", 0x004E: "DEPTHMAP_OFFSET",
    0x004F: "SH_OUTMAP_TOTAL", 0x0050: "SH_OUTMAP_O0", 0x0051: "SH_OUTMAP_O1", 0x0052: "SH_OUTMAP_O2",
    0x0053: "SH_OUTMAP_O3", 0x0054: "SH_OUTMAP_O4", 0x0055: "SH_OUTMAP_O5", 0x0056: "SH_OUTMAP_O6", 0x0057: "0057",
    0x0058: "0058", 0x0059: "0059", 0x005A: "005A", 0x005B: "005B", 0x005C: "005C", 0x005D: "005D", 0x005E: "005E",
    0x005F: "005F", 0x0060: "0060", 0x0061: "EARLYDEPTH_FUNC", 0x0062: "EARLYDEPTH_TEST1", 0x0063: "EARLYDEPTH_CLEAR",
    0x0064: "SH_OUTATTR_MODE", 0x0065: "SCISSORTEST_MODE", 0x0066: "SCISSORTEST_POS", 0x0067: "SCISSORTEST_DIM",
    0x0068: "VIEWPORT_XY", 0x0069: "0069", 0x006A: "EARLYDEPTH_DATA", 0x006B: "006B", 0x006C: "006C",
    0x006D: "DEPTHMAP_ENABLE", 0x006E: "RENDERBUF_DIM", 0x006F: "SH_OUTATTR_CLOCK", 0x0070: "0070", 0x0071: "0071",
    0x0072: "0072", 0x0073: "0073", 0x0074: "0074", 0x0075: "0075", 0x0076: "0076", 0x0077: "0077", 0x0078: "0078",
    0x0079: "0079", 0x007A: "007A", 0x007B: "007B", 0x007C: "007C", 0x007D: "007D", 0x007E: "007E", 0x007F: "007F",
    0x0080: "TEXUNIT_CONFIG", 0x0081: "TEXUNIT0_BORDER_COLOR", 0x0082: "TEXUNIT0_DIM", 0x0083: "TEXUNIT0_PARAM",
    0x0084: "TEXUNIT0_LOD", 0x0085: "TEXUNIT0_ADDR1", 0x0086: "TEXUNIT0_ADDR2", 0x0087: "TEXUNIT0_ADDR3",
    0x0088: "TEXUNIT0_ADDR4", 0x0089: "TEXUNIT0_ADDR5", 0x008A: "TEXUNIT0_ADDR6", 0x008B: "TEXUNIT0_SHADOW",
    0x008C: "008C", 0x008D: "008D", 0x008E: "TEXUNIT0_TYPE", 0x008F: "LIGHTING_ENABLE0", 0x0090: "0090",
    0x0091: "TEXUNIT1_BORDER_COLOR", 0x0092: "TEXUNIT1_DIM", 0x0093: "TEXUNIT1_PARAM", 0x0094: "TEXUNIT1_LOD",
    0x0095: "TEXUNIT1_ADDR", 0x0096: "TEXUNIT1_TYPE", 0x0097: "0097", 0x0098: "0098", 0x0099: "TEXUNIT2_BORDER_COLOR",
    0x009A: "TEXUNIT2_DIM", 0x009B: "TEXUNIT2_PARAM", 0x009C: "TEXUNIT2_LOD", 0x009D: "TEXUNIT2_ADDR",
    0x009E: "TEXUNIT2_TYPE", 0x009F: "009F", 0x00A0: "00A0", 0x00A1: "00A1", 0x00A2: "00A2", 0x00A3: "00A3",
    0x00A4: "00A4", 0x00A5: "00A5", 0x00A6: "00A6", 0x00A7: "00A7", 0x00A8: "TEXUNIT3_PROCTEX0",
    0x00A9: "TEXUNIT3_PROCTEX1", 0x00AA: "TEXUNIT3_PROCTEX2", 0x00AB: "TEXUNIT3_PROCTEX3", 0x00AE: "00AE",
    0x00AF: "PROCTEX_LUT", 0x00B0: "PROCTEX_LUT_DATA0", 0x00B1: "PROCTEX_LUT_DATA1", 0x00B2: "PROCTEX_LUT_DATA2",
    0x00B3: "PROCTEX_LUT_DATA3", 0x00B4: "PROCTEX_LUT_DATA4", 0x00B5: "PROCTEX_LUT_DATA5",
    0x00B6: "PROCTEX_LUT_DATA6", 0x00B7: "PROCTEX_LUT_DATA7", 0x00B8: "00B8", 0x00B9: "00B9", 0x00BA: "00BA",
    0x00BB: "00BB", 0x00BC: "00BC", 0x00BD: "00BD", 0x00BE: "00BE", 0x00BF: "00BF", 0x00C0: "TEXENV0_SOURCE",
    0x00C1: "TEXENV0_OPERAND", 0x00C2: "TEXENV0_COMBINER", 0x00C3: "TEXENV0_COLOR", 0x00C4: "TEXENV0_SCALE",
    0x00C5: "00C5", 0x00C6: "00C6", 0x00C7: "00C7", 0x00C8: "TEXENV1_SOURCE", 0x00C9: "TEXENV1_OPERAND",
    0x00CA: "TEXENV1_COMBINER", 0x00CB: "TEXENV1_COLOR", 0x00CC: "TEXENV1_SCALE", 0x00CD: "00CD", 0x00CE: "00CE",
    0x00CF: "00CF", 0x00D0: "TEXENV2_SOURCE", 0x00D1: "TEXENV2_OPERAND", 0x00D2: "TEXENV2_COMBINER",
    0x00D3: "TEXENV2_COLOR", 0x00D4: "TEXENV2_SCALE", 0x00D5: "00D5", 0x00D6: "00D6", 0x00D7: "00D7",
    0x00D8: "TEXENV3_SOURCE", 0x00D9: "TEXENV3_OPERAND", 0x00DA: "TEXENV3_COMBINER", 0x00DB: "TEXENV3_COLOR",
    0x00DC: "TEXENV3_SCALE", 0x00DD: "00DD", 0x00DE: "00DE", 0x00DF: "00DF", 0x00E0: "TEXENV_UPDATE_BUFFER",
    0x00E1: "FOG_COLOR", 0x00E2: "00E2", 0x00E3: "00E3", 0x00E4: "GAS_ATTENUATION", 0x00E5: "GAS_ACCMAX",
    0x00E6: "FOG_LUT_INDEX", 0x00E7: "00E7", 0x00E8: "FOG_LUT_DATA0", 0x00E9: "FOG_LUT_DATA1",
    0x00EA: "FOG_LUT_DATA2", 0x00EB: "FOG_LUT_DATA3", 0x00EC: "FOG_LUT_DATA4", 0x00ED: "FOG_LUT_DATA5",
    0x00EE: "FOG_LUT_DATA6", 0x00EF: "FOG_LUT_DATA7", 0x00F0: "TEXENV4_SOURCE", 0x00F1: "TEXENV4_OPERAND",
    0x00F2: "TEXENV4_COMBINER", 0x00F3: "TEXENV4_COLOR", 0x00F4: "TEXENV4_SCALE", 0x00F5: "00F5", 0x00F6: "00F6",
    0x00F7: "00F7", 0x00F8: "TEXENV5_SOURCE", 0x00F9: "TEXENV5_OPERAND", 0x00FA: "TEXENV5_COMBINER",
    0x00FB: "TEXENV5_COLOR", 0x00FC: "TEXENV5_SCALE", 0x00FD: "TEXENV_BUFFER_COLOR", 0x00FE: "00FE", 0x00FF: "00FF",
    0x0100: "COLOR_OPERATION", 0x0101: "BLEND_FUNC", 0x0102: "LOGIC_OP", 0x0103: "BLEND_COLOR",
    0x0104: "FRAGOP_ALPHA_TEST", 0x0105: "STENCIL_TEST", 0x0106: "STENCIL_OP", 0x0107: "DEPTH_COLOR_MASK",
    0x0108: "0108", 0x0109: "0109", 0x010A: "010A", 0x010B: "010B", 0x010C: "010C", 0x010D: "010D", 0x010E: "010E",
    0x010F: "010F", 0x0110: "FRAMEBUFFER_INVALIDATE", 0x0111: "FRAMEBUFFER_FLUSH", 0x0112: "COLORBUFFER_READ",
    0x0113: "COLORBUFFER_WRITE", 0x0114: "DEPTHBUFFER_READ", 0x0115: "DEPTHBUFFER_WRITE",
    0x0116: "DEPTHBUFFER_FORMAT", 0x0117: "COLORBUFFER_FORMAT", 0x0118: "EARLYDEPTH_TEST2", 0x0119: "0119",
    0x011A: "011A", 0x011B: "FRAMEBUFFER_BLOCK32", 0x011C: "DEPTHBUFFER_LOC", 0x011D: "COLORBUFFER_LOC",
    0x011E: "FRAMEBUFFER_DIM", 0x011F: "011F", 0x0120: "GAS_LIGHT_XY", 0x0121: "GAS_LIGHT_Z",
    0x0122: "GAS_LIGHT_Z_COLOR", 0x0123: "GAS_LUT_INDEX", 0x0124: "GAS_LUT_DATA", 0x0125: "GAS_ACCMAX_FEEDBACK",
    0x0126: "GAS_DELTAZ_DEPTH", 0x0127: "0127", 0x0128: "0128", 0x0129: "0129", 0x012A: "012A", 0x012B: "012B",
    0x012C: "012C", 0x012D: "012D", 0x012E: "012E", 0x012F: "012F", 0x0130: "FRAGOP_SHADOW", 0x0131: "0131",
    0x0132: "0132", 0x0133: "0133", 0x0134: "0134", 0x0135: "0135", 0x0136: "0136", 0x0137: "0137", 0x0138: "0138",
    0x0139: "0139", 0x013A: "013A", 0x013B: "013B", 0x013C: "013C", 0x013D: "013D", 0x013E: "013E", 0x013F: "013F",
    0x0140: "LIGHT0_SPECULAR0", 0x0141: "LIGHT0_SPECULAR1", 0x0142: "LIGHT0_DIFFUSE", 0x0143: "LIGHT0_AMBIENT",
    0x0144: "LIGHT0_XY", 0x0145: "LIGHT0_Z", 0x0146: "LIGHT0_SPOTDIR_XY", 0x0147: "LIGHT0_SPOTDIR_Z", 0x0148: "0148",
    0x0149: "LIGHT0_CONFIG", 0x014A: "LIGHT0_ATTENUATION_BIAS", 0x014B: "LIGHT0_ATTENUATION_SCALE", 0x014C: "014C",
    0x014D: "014D", 0x014E: "014E", 0x014F: "014F", 0x0150: "LIGHT1_SPECULAR0", 0x0151: "LIGHT1_SPECULAR1",
    0x0152: "LIGHT1_DIFFUSE", 0x0153: "LIGHT1_AMBIENT", 0x0154: "LIGHT1_XY", 0x0155: "LIGHT1_Z",
    0x0156: "LIGHT1_SPOTDIR_XY", 0x0157: "LIGHT1_SPOTDIR_Z", 0x0158: "0158", 0x0159: "LIGHT1_CONFIG",
    0x015A: "LIGHT1_ATTENUATION_BIAS", 0x015B: "LIGHT1_ATTENUATION_SCALE", 0x015C: "015C", 0x015D: "015D",
    0x015E: "015E", 0x015F: "015F", 0x0160: "LIGHT2_SPECULAR0", 0x0161: "LIGHT2_SPECULAR1", 0x0162: "LIGHT2_DIFFUSE",
    0x0163: "LIGHT2_AMBIENT", 0x0164: "LIGHT2_XY", 0x0165: "LIGHT2_Z", 0x0166: "LIGHT2_SPOTDIR_XY",
    0x0167: "LIGHT2_SPOTDIR_Z", 0x0168: "0168", 0x0169: "LIGHT2_CONFIG", 0x016A: "LIGHT2_ATTENUATION_BIAS",
    0x016B: "LIGHT2_ATTENUATION_SCALE", 0x016C: "016C", 0x016D: "016D", 0x016E: "016E", 0x016F: "016F",
    0x0170: "LIGHT3_SPECULAR0", 0x0171: "LIGHT3_SPECULAR1", 0x0172: "LIGHT3_DIFFUSE", 0x0173: "LIGHT3_AMBIENT",
    0x0174: "LIGHT3_XY", 0x0175: "LIGHT3_Z", 0x0176: "LIGHT3_SPOTDIR_XY", 0x0177: "LIGHT3_SPOTDIR_Z", 0x0178: "0178",
    0x0179: "LIGHT3_CONFIG", 0x017A: "LIGHT3_ATTENUATION_BIAS", 0x017B: "LIGHT3_ATTENUATION_SCALE", 0x017C: "017C",
    0x017D: "017D", 0x017E: "017E", 0x017F: "017F", 0x0180: "LIGHT4_SPECULAR0", 0x0181: "LIGHT4_SPECULAR1",
    0x0182: "LIGHT4_DIFFUSE", 0x0183: "LIGHT4_AMBIENT", 0x0184: "LIGHT4_XY", 0x0185: "LIGHT4_Z",
    0x0186: "LIGHT4_SPOTDIR_XY", 0x0187: "LIGHT4_SPOTDIR_Z", 0x0188: "0188", 0x0189: "LIGHT4_CONFIG",
    0x018A: "LIGHT4_ATTENUATION_BIAS", 0x018B: "LIGHT4_ATTENUATION_SCALE", 0x018C: "018C", 0x018D: "018D",
    0x018E: "018E", 0x018F: "018F", 0x0190: "LIGHT5_SPECULAR0", 0x0191: "LIGHT5_SPECULAR1", 0x0192: "LIGHT5_DIFFUSE",
    0x0193: "LIGHT5_AMBIENT", 0x0194: "LIGHT5_XY", 0x0195: "LIGHT5_Z", 0x0196: "LIGHT5_SPOTDIR_XY",
    0x0197: "LIGHT5_SPOTDIR_Z", 0x0198: "0198", 0x0199: "LIGHT5_CONFIG", 0x019A: "LIGHT5_ATTENUATION_BIAS",
    0x019B: "LIGHT5_ATTENUATION_SCALE", 0x019C: "019C", 0x019D: "019D", 0x019E: "019E", 0x019F: "019F",
    0x01A0: "LIGHT6_SPECULAR0", 0x01A1: "LIGHT6_SPECULAR1", 0x01A2: "LIGHT6_DIFFUSE", 0x01A3: "LIGHT6_AMBIENT",
    0x01A4: "LIGHT6_XY", 0x01A5: "LIGHT6_Z", 0x01A6: "LIGHT6_SPOTDIR_XY", 0x01A7: "LIGHT6_SPOTDIR_Z", 0x01A8: "01A8",
    0x01A9: "LIGHT6_CONFIG", 0x01AA: "LIGHT6_ATTENUATION_BIAS", 0x01AB: "LIGHT6_ATTENUATION_SCALE", 0x01AC: "01AC",
    0x01AD: "01AD", 0x01AE: "01AE", 0x01AF: "01AF", 0x01B0: "LIGHT7_SPECULAR0", 0x01B1: "LIGHT7_SPECULAR1",
    0x01B2: "LIGHT7_DIFFUSE", 0x01B3: "LIGHT7_AMBIENT", 0x01B4: "LIGHT7_XY", 0x01B5: "LIGHT7_Z",
    0x01B6: "LIGHT7_SPOTDIR_XY", 0x01B7: "LIGHT7_SPOTDIR_Z", 0x01B8: "01B8", 0x01B9: "LIGHT7_CONFIG",
    0x01BA: "LIGHT7_ATTENUATION_BIAS", 0x01BB: "LIGHT7_ATTENUATION_SCALE", 0x01BC: "01BC", 0x01BD: "01BD",
    0x01BE: "01BE", 0x01BF: "01BF", 0x01C0: "LIGHTING_AMBIENT", 0x01C1: "01C1", 0x01C2: "LIGHTING_NUM_LIGHTS",
    0x01C3: "LIGHTING_CONFIG0", 0x01C4: "LIGHTING_CONFIG1", 0x01C5: "LIGHTING_LUT_INDEX", 0x01C6: "LIGHTING_ENABLE1",
    0x01C7: "01C7", 0x01C8: "LIGHTING_LUT_DATA0", 0x01C9: "LIGHTING_LUT_DATA1", 0x01CA: "LIGHTING_LUT_DATA2",
    0x01CB: "LIGHTING_LUT_DATA3", 0x01CC: "LIGHTING_LUT_DATA4", 0x01CD: "LIGHTING_LUT_DATA5",
    0x01CE: "LIGHTING_LUT_DATA6", 0x01CF: "LIGHTING_LUT_DATA7", 0x01D0: "LIGHTING_LUTINPUT_ABS",
    0x01D1: "LIGHTING_LUTINPUT_SELECT", 0x01D2: "LIGHTING_LUTINPUT_SCALE", 0x01D3: "01D3", 0x01D4: "01D4",
    0x01D5: "01D5", 0x01D6: "01D6", 0x01D7: "01D7", 0x01D8: "01D8", 0x01D9: "LIGHTING_LIGHT_PERMUTATION",
    0x01DA: "01DA", 0x01DB: "01DB", 0x01DC: "01DC", 0x01DD: "01DD", 0x01DE: "01DE", 0x01DF: "01DF", 0x01E0: "01E0",
    0x01E1: "01E1", 0x01E2: "01E2", 0x01E3: "01E3", 0x01E4: "01E4", 0x01E5: "01E5", 0x01E6: "01E6", 0x01E7: "01E7",
    0x01E8: "01E8", 0x01E9: "01E9", 0x01EA: "01EA", 0x01EB: "01EB", 0x01EC: "01EC", 0x01ED: "01ED", 0x01EE: "01EE",
    0x01EF: "01EF", 0x01F0: "01F0", 0x01F1: "01F1", 0x01F2: "01F2", 0x01F3: "01F3", 0x01F4: "01F4", 0x01F5: "01F5",
    0x01F6: "01F6", 0x01F7: "01F7", 0x01F8: "01F8", 0x01F9: "01F9", 0x01FA: "01FA", 0x01FB: "01FB", 0x01FC: "01FC",
    0x01FD: "01FD", 0x01FE: "01FE", 0x01FF: "01FF", 0x0200: "ATTRIBBUFFERS_LOC", 0x0201: "ATTRIBBUFFERS_FORMAT_LOW",
    0x0202: "ATTRIBBUFFERS_FORMAT_HIGH", 0x0203: "ATTRIBBUFFER0_OFFSET", 0x0204: "ATTRIBBUFFER0_CONFIG1",
    0x0205: "ATTRIBBUFFER0_CONFIG2", 0x0206: "ATTRIBBUFFER1_OFFSET", 0x0207: "ATTRIBBUFFER1_CONFIG1",
    0x0208: "ATTRIBBUFFER1_CONFIG2", 0x0209: "ATTRIBBUFFER2_OFFSET", 0x020A: "ATTRIBBUFFER2_CONFIG1",
    0x020B: "ATTRIBBUFFER2_CONFIG2", 0x020C: "ATTRIBBUFFER3_OFFSET", 0x020D: "ATTRIBBUFFER3_CONFIG1",
    0x020E: "ATTRIBBUFFER3_CONFIG2", 0x020F: "ATTRIBBUFFER4_OFFSET", 0x0210: "ATTRIBBUFFER4_CONFIG1",
    0x0211: "ATTRIBBUFFER4_CONFIG2", 0x0212: "ATTRIBBUFFER5_OFFSET", 0x0213: "ATTRIBBUFFER5_CONFIG1",
    0x0214: "ATTRIBBUFFER5_CONFIG2", 0x0215: "ATTRIBBUFFER6_OFFSET", 0x0216: "ATTRIBBUFFER6_CONFIG1",
    0x0217: "ATTRIBBUFFER6_CONFIG2", 0x0218: "ATTRIBBUFFER7_OFFSET", 0x0219: "ATTRIBBUFFER7_CONFIG1",
    0x021A: "ATTRIBBUFFER7_CONFIG2", 0x021B: "ATTRIBBUFFER8_OFFSET", 0x021C: "ATTRIBBUFFER8_CONFIG1",
    0x021D: "ATTRIBBUFFER8_CONFIG2", 0x021E: "ATTRIBBUFFER9_OFFSET", 0x021F: "ATTRIBBUFFER9_CONFIG1",
    0x0220: "ATTRIBBUFFER9_CONFIG2", 0x0221: "ATTRIBBUFFERA_OFFSET", 0x0222: "ATTRIBBUFFERA_CONFIG1",
    0x0223: "ATTRIBBUFFERA_CONFIG2", 0x0224: "ATTRIBBUFFERB_OFFSET", 0x0225: "ATTRIBBUFFERB_CONFIG1",
    0x0226: "ATTRIBBUFFERB_CONFIG2", 0x0227: "INDEXBUFFER_CONFIG", 0x0228: "NUMVERTICES", 0x0229: "GEOSTAGE_CONFIG",
    0x022A: "VERTEX_OFFSET", 0x022B: "022B", 0x022C: "022C", 0x022D: "POST_VERTEX_CACHE_NUM", 0x022E: "DRAWARRAYS",
    0x022F: "DRAWELEMENTS", 0x0230: "0230", 0x0231: "VTX_FUNC", 0x0232: "FIXEDATTRIB_INDEX",
    0x0233: "FIXEDATTRIB_DATA0", 0x0234: "FIXEDATTRIB_DATA1", 0x0235: "FIXEDATTRIB_DATA2", 0x0236: "0236",
    0x0237: "0237", 0x0238: "CMDBUF_SIZE0", 0x0239: "CMDBUF_SIZE1", 0x023A: "CMDBUF_ADDR0", 0x023B: "CMDBUF_ADDR1",
    0x023C: "CMDBUF_JUMP0", 0x023D: "CMDBUF_JUMP1", 0x023E: "023E", 0x023F: "023F", 0x0240: "0240", 0x0241: "0241",
    0x0242: "VSH_NUM_ATTR", 0x0243: "0243", 0x0244: "VSH_COM_MODE", 0x0245: "START_DRAW_FUNC0", 0x0246: "0246",
    0x0247: "0247", 0x0248: "0248", 0x0249: "0249", 0x024A: "VSH_OUTMAP_TOTAL1", 0x024B: "024B", 0x024C: "024C",
    0x024D: "024D", 0x024E: "024E", 0x024F: "024F", 0x0250: "0250", 0x0251: "VSH_OUTMAP_TOTAL2", 0x0252: "GSH_MISC0",
    0x0253: "GEOSTAGE_CONFIG2", 0x0254: "GSH_MISC1", 0x0255: "0255", 0x0256: "0256", 0x0257: "0257", 0x0258: "0258",
    0x0259: "0259", 0x025A: "025A", 0x025B: "025B", 0x025C: "025C", 0x025D: "025D", 0x025E: "PRIMITIVE_CONFIG",
    0x025F: "RESTART_PRIMITIVE", 0x0260: "0260", 0x0261: "0261", 0x0262: "0262", 0x0263: "0263", 0x0264: "0264",
    0x0265: "0265", 0x0266: "0266", 0x0267: "0267", 0x0268: "0268", 0x0269: "0269", 0x026A: "026A", 0x026B: "026B",
    0x026C: "026C", 0x026D: "026D", 0x026E: "026E", 0x026F: "026F", 0x0270: "0270", 0x0271: "0271", 0x0272: "0272",
    0x0273: "0273", 0x0274: "0274", 0x0275: "0275", 0x0276: "0276", 0x0277: "0277", 0x0278: "0278", 0x0279: "0279",
    0x027A: "027A", 0x027B: "027B", 0x027C: "027C", 0x027D: "027D", 0x027E: "027E", 0x027F: "027F",
    0x0280: "GSH_BOOLUNIFORM", 0x0281: "GSH_INTUNIFORM_I0", 0x0282: "GSH_INTUNIFORM_I1", 0x0283: "GSH_INTUNIFORM_I2",
    0x0284: "GSH_INTUNIFORM_I3", 0x0285: "0285", 0x0286: "0286", 0x0287: "0287", 0x0288: "0288",
    0x0289: "GSH_INPUTBUFFER_CONFIG", 0x028A: "GSH_ENTRYPOINT", 0x028B: "GSH_ATTRIBUTES_PERMUTATION_LOW",
    0x028C: "GSH_ATTRIBUTES_PERMUTATION_HIGH", 0x028D: "GSH_OUTMAP_MASK", 0x028E: "028E",
    0x028F: "GSH_CODETRANSFER_END", 0x0290: "GSH_FLOATUNIFORM_CONFIG", 0x0291: "GSH_FLOATUNIFORM_DATA",
    0x0299: "0299", 0x029A: "029A", 0x029B: "GSH_CODETRANSFER_CONFIG", 0x029C: "GSH_CODETRANSFER_DATA",
    0x02A4: "02A4", 0x02A5: "GSH_OPDESCS_CONFIG", 0x02A6: "GSH_OPDESCS_DATA", 0x02AE: "02AE", 0x02AF: "02AF",
    0x02B0: "VSH_BOOLUNIFORM", 0x02B1: "VSH_INTUNIFORM_I0", 0x02B2: "VSH_INTUNIFORM_I1", 0x02B3: "VSH_INTUNIFORM_I2",
    0x02B4: "VSH_INTUNIFORM_I3", 0x02B5: "02B5", 0x02B6: "02B6", 0x02B7: "02B7", 0x02B8: "02B8",
    0x02B9: "VSH_INPUTBUFFER_CONFIG", 0x02BA: "VSH_ENTRYPOINT", 0x02BB: "VSH_ATTRIBUTES_PERMUTATION_LOW",
    0x02BC: "VSH_ATTRIBUTES_PERMUTATION_HIGH", 0x02BD: "VSH_OUTMAP_MASK", 0x02BE: "02BE",
    0x02BF: "VSH_CODETRANSFER_END", 0x02C0: "VSH_FLOATUNIFORM_CONFIG", 0x02C1: "VSH_FLOATUNIFORM_DATA",
    0x02C9: "02C9", 0x02CA: "02CA", 0x02CB: "VSH_CODETRANSFER_CONFIG", 0x02CC: "VSH_CODETRANSFER_DATA",
    0x02D4: "02D4", 0x02D5: "VSH_OPDESCS_CONFIG", 0x02D6: "VSH_OPDESCS_DATA", 0x02DE: "02DE", 0x02DF: "02DF",
    0x02E0: "02E0", 0x02E1: "02E1", 0x02E2: "02E2", 0x02E3: "02E3", 0x02E4: "02E4", 0x02E5: "02E5", 0x02E6: "02E6",
    0x02E7: "02E7", 0x02E8: "02E8", 0x02E9: "02E9", 0x02EA: "02EA", 0x02EB: "02EB", 0x02EC: "02EC", 0x02ED: "02ED",
    0x02EE: "02EE", 0x02EF: "02EF", 0x02F0: "02F0", 0x02F1: "02F1", 0x02F2: "02F2", 0x02F3: "02F3", 0x02F4: "02F4",
    0x02F5: "02F5", 0x02F6: "02F6", 0x02F7: "02F7", 0x02F8: "02F8", 0x02F9: "02F9", 0x02FA: "02FA", 0x02FB: "02FB",
    0x02FC: "02FC", 0x02FD: "02FD", 0x02FE: "02FE", 0x02FF: "02FF",
}

LINEAR = (0x20000000, 0x30000000)
VRAM = (0x18000000, 0x18600000)

# registers whose value is an address >> 3, with their required alignment in bytes (filled from the names)
LOC_NAMES = ("COLORBUFFER_LOC", "DEPTHBUFFER_LOC", "ATTRIBBUFFERS_LOC", "TEXUNIT0_ADDR1", "TEXUNIT0_ADDR2",
             "TEXUNIT0_ADDR3", "TEXUNIT0_ADDR4", "TEXUNIT0_ADDR5", "TEXUNIT0_ADDR6", "TEXUNIT1_ADDR", "TEXUNIT2_ADDR",
             "TEXUNIT0_SHADOWCUBE_ADDR", "TEXUNIT0_ADDR", "VSH_CODETRANSFER_ADDR", "FRAMEBUFFER_ADDR")
NAME_TO_ID = {v: k for k, v in REG_NAMES.items()}
ADDR_REGS = {}
for n in LOC_NAMES:
    if n in NAME_TO_ID:
        ADDR_REGS[NAME_TO_ID[n]] = 16 if n == "ATTRIBBUFFERS_LOC" else 8
for k, v in REG_NAMES.items():
    if v in ("TEXUNIT0_ADDR1", "TEXUNIT1_ADDR", "TEXUNIT2_ADDR") or v.startswith("TEXUNIT0_ADDR"):
        ADDR_REGS[k] = 8
ATTR_OFFSET_REGS = {NAME_TO_ID[n]: 16 for n in REG_NAMES.values() if n.startswith("ATTRIBBUFFER") and n.endswith("_OFFSET")}
IDXBUF = NAME_TO_ID.get("INDEXBUFFER_CONFIG")
REG_MAX = 0x300


def name_of(r):
    """The register's name; the 8-register data ports (uniform data, code and operand descriptor transfer) only
    name their first register in libctru, the others are shown as NAME+k."""
    n = REG_NAMES.get(r)
    if n is not None:
        return n
    for k in range(1, 8):
        b = REG_NAMES.get(r - k)
        if b is not None and b.endswith(("_DATA", "_DATA0")):
            return "%s+%d" % (b, k)
    return None


class Cmd:
    __slots__ = ("pos", "reg", "mask", "extra", "consec", "params", "bad")

    def __init__(self, pos, reg, mask, extra, consec, params):
        self.pos, self.reg, self.mask, self.extra, self.consec, self.params = pos, reg, mask, extra, consec, params
        self.bad = []

    def span(self):
        n = len(self.params)
        return range(self.reg, self.reg + (n if self.consec else 1))


def load(path):
    data = open(path, "rb").read()
    if len(data) % 4:
        print(f"{path}: size {len(data)} is not a multiple of 4", file=sys.stderr)
        data = data[: len(data) // 4 * 4]
    return list(struct.unpack("<%dI" % (len(data) // 4), data))


def piece_map(txt_path):
    """[(first word, list number, call depth)] from the piece<i>= lines of a dump .txt (gpudump.c writes every list the
    GPU runs for the record, flat, in one .bin: the lists handed to GX_ProcessCommandList, then the head list, with
    chunks a list calls spliced in after the call). Empty for a single-list dump from before that format."""
    out = []
    if not txt_path or not os.path.exists(txt_path):
        return out
    for line in open(txt_path):
        if line.startswith("piece") and "=list " in line:
            f = line.split("=", 1)[1].split()
            # list L depth D word W words N at A
            out.append((int(f[5]), int(f[1]), int(f[3])))
    return out


def where(pieces, pos):
    """' [list L]' or ' [list L, called chunk]' for the word offset pos; '' for a single-list dump."""
    hit = None
    for first, lst, depth in pieces:
        if first <= pos:
            hit = (lst, depth)
        else:
            break
    if hit is None:
        return ""
    return " [list %d%s]" % (hit[0], ", called chunk" if hit[1] else "")


def decode(words):
    cmds = []
    i = 0
    n = len(words)
    while i < n:
        if i + 1 >= n:
            c = Cmd(i, -1, 0, 0, 0, [words[i]])
            c.bad.append("list ends inside a command (one word left)")
            cmds.append(c)
            break
        p0, hdr = words[i], words[i + 1]
        reg, mask, extra, consec = hdr & 0xFFFF, (hdr >> 16) & 0xF, (hdr >> 20) & 0xFF, hdr >> 31
        c = Cmd(i, reg, mask, extra, consec, [p0])
        if (hdr >> 28) & 0x7:
            c.bad.append("header bits 28-30 set (%X)" % ((hdr >> 28) & 7))
        end = i + 2 + extra
        if end > n:
            c.bad.append("list ends inside a command (%d of %d parameter words)" % (n - i - 2, extra))
            c.params += words[i + 2 : n]
            cmds.append(c)
            break
        c.params += words[i + 2 : end]
        pad = (extra + 2) & 1
        if pad:
            if end < n and words[end] != 0:
                c.bad.append("nonzero padding word %08X" % words[end])
            end += 1
        cmds.append(c)
        i = end
    return cmds


def in_range(a, rng):
    return rng[0] <= a < rng[1]


#
# Hardware rules, by where they come from. Every finding of these rules starts with its tag:
#   [documented]  from the project docs (PORT_3DS_PLAN.md, STAR3D_NOTES.md, PORT_3DS_TESTING.md)
#   [probe]       confirmed on the New 3DS by the gpuprobe (docs/archive/PORT_3DS_GPU_RULES.md); none yet
# The rules read the register state at each draw trigger (DRAWARRAYS / DRAWELEMENTS).
#
REG = {v: k for k, v in REG_NAMES.items() if not v[0].isdigit()}
R_DRAWARRAYS, R_DRAWELEMENTS = REG["DRAWARRAYS"], REG["DRAWELEMENTS"]
R_NUMVERTICES = REG["NUMVERTICES"]
R_VP_W, R_VP_INVW, R_VP_H, R_VP_INVH = (REG["VIEWPORT_WIDTH"], REG["VIEWPORT_INVW"], REG["VIEWPORT_HEIGHT"],
                                        REG["VIEWPORT_INVH"])
R_SC_MODE, R_SC_POS, R_SC_DIM = REG["SCISSORTEST_MODE"], REG["SCISSORTEST_POS"], REG["SCISSORTEST_DIM"]
R_TEX_CONFIG = REG["TEXUNIT_CONFIG"]
R_OUTMAP_O = [REG["SH_OUTMAP_O%d" % i] for i in range(7)]
R_VSH_CODE_CFG, R_VSH_CODE_DATA = REG["VSH_CODETRANSFER_CONFIG"], REG["VSH_CODETRANSFER_DATA"]
R_VSH_OPD_CFG, R_VSH_OPD_DATA = REG["VSH_OPDESCS_CONFIG"], REG["VSH_OPDESCS_DATA"]
R_VSH_ENTRY = REG["VSH_ENTRYPOINT"]

# texture unit: (address register, type register); the type register's low 4 bits are the format
TEX_UNITS = [(REG["TEXUNIT0_ADDR1"], REG["TEXUNIT0_TYPE"]), (REG["TEXUNIT1_ADDR"], REG["TEXUNIT1_TYPE"]),
             (REG["TEXUNIT2_ADDR"], REG["TEXUNIT2_TYPE"])]
TEX_FORMATS = {0: "RGBA8", 1: "RGB8", 2: "RGB5A1", 3: "RGB565", 4: "RGBA4", 5: "LA8", 6: "HILO8", 7: "L8", 8: "A8",
               9: "LA4", 10: "L4", 11: "A4", 12: "ETC1", 13: "ETC1A4"}
# Base address alignment in bytes per texture format. The register holds address >> 3, so 8 always holds.
#   documented: STAR3D_NOTES.md: "unaligned RGB565 texture bases fail on hardware" (the alignment is not stated: 128
#   is assumed, the largest the probe tests, until the probe gives the real one)
TEX_ALIGN_DOCUMENTED = {"RGB565": 128}
#   probe: filled from docs/archive/PORT_3DS_GPU_RULES.md after the console run, e.g. {"RGB565": 64, "ETC1": 16}
TEX_ALIGN_PROBE = {}


def f24(v):
    """A PICA float24 (sign, 7 exponent bits, 16 mantissa bits) as a Python float; 0 for a zero exponent."""
    v &= 0xFFFFFF
    e = (v >> 16) & 0x7F
    if e == 0:
        return 0.0
    m = 1.0 + (v & 0xFFFF) / 65536.0
    x = m * 2.0 ** (e - 63)
    return -x if v >> 23 else x


def f31_nonfinite(v):
    """A PICA float31 (sign, 7 exponent bits, 23 mantissa bits) with the largest exponent: what 1/0 becomes."""
    return ((v >> 23) & 0x7F) == 0x7F


# Vertex shader instructions that write a destination register, and where the destination and operand descriptor sit
# (3dbrew "Shader Instruction Set"): arithmetic formats have dest in bits 21-25 and the descriptor in bits 0-6;
# MAD has dest in bits 24-28 and the descriptor in bits 0-4. Destination 0x00-0x0F is an output register.
DEST_21 = set(range(0x00, 0x10)) | {0x13, 0x18, 0x19, 0x1A, 0x1B}
DEST_24 = set(range(0x38, 0x40))


OP_END = 0x22


def shader_output_writes(code, opdescs, entry=0):
    """{output register: mask of components written (bit 0 = x ... bit 3 = w)} over the instructions from the entry
    point to the first END (a straight scan: both arms of an if are counted).
    The operand descriptor's destination mask is bits 0-3 with bit 3 = x."""
    out = {}
    for w in code[entry:]:
        op = w >> 26
        if op == OP_END:
            break
        if op in DEST_21:
            dest, desc = (w >> 21) & 0x1F, w & 0x7F
        elif op in DEST_24:
            dest, desc = (w >> 24) & 0x1F, w & 0x1F
        else:
            continue
        if dest >= 0x10 or desc >= len(opdescs):
            continue
        dm = opdescs[desc] & 0xF
        out[dest] = out.get(dest, 0) | (((dm >> 3) & 1) | ((dm >> 2) & 1) << 1 | ((dm >> 1) & 1) << 2 | (dm & 1) << 3)
    return out


OP_MOVA = 0x12
OP_FLOW = {0x24: "CALL", 0x25: "CALLC", 0x26: "CALLU", 0x27: "IFU", 0x28: "IFC", 0x29: "LOOP", 0x2C: "JMPC", 0x2D: "JMPU"}
DEST_MAD = set(range(0x30, 0x40))  # MADI and MAD: dest in bits 24-28
PATH_BUDGET = 200000


def _write_mask(w, opdescs):
    """(output register, component mask bit 0 = x) written by instruction w, or None."""
    op = w >> 26
    if op in DEST_21:
        dest, desc = (w >> 21) & 0x1F, w & 0x7F
    elif op in DEST_MAD:
        dest, desc = (w >> 24) & 0x1F, w & 0x1F
    else:
        return None
    if dest >= 0x10 or desc >= len(opdescs):
        return None
    dm = opdescs[desc] & 0xF
    return dest, ((dm >> 3) & 1) | ((dm >> 2) & 1) << 1 | ((dm >> 1) & 1) << 2 | (dm & 1) << 3


def shader_path_counts(code, opdescs, entry=0):
    """Walks every path of the shader (both arms of IFU / IFC, taken and not taken JMPC / JMPU, CALLs inlined, a LOOP
    body once) from the entry point and returns (finals, loop_writes, complete). finals is a set of tuples: for each
    path that ends (END, or the end of the code) the number of writes (capped at 2) of every output component, index
    4 * register + component. loop_writes lists the (register, component mask) written inside a LOOP body, where the
    write count depends on the loop count. complete is False when the walk gave up (too many paths)."""
    finals = set()
    loop_writes = []
    budget = [PATH_BUDGET]
    n = len(code)

    def run(states, pc, stop, in_loop):
        # states: set of count tuples; returns the set that reaches `stop` (END ends a path: it goes to finals)
        while pc < stop and pc < n and states:
            budget[0] -= 1
            if budget[0] < 0:
                return set()
            w = code[pc]
            op = w >> 26
            if op == OP_END:
                finals.update(states)
                return set()
            wm = _write_mask(w, opdescs)
            if wm is not None:
                reg, mask = wm
                if in_loop and mask:
                    loop_writes.append((reg, mask))
                new = set()
                for st in states:
                    l = list(st)
                    for c in range(4):
                        if mask >> c & 1:
                            l[4 * reg + c] = min(2, l[4 * reg + c] + 1)
                    new.add(tuple(l))
                states = new
            elif op in OP_FLOW:
                dst, num = (w >> 10) & 0xFFF, w & 0xFF
                name = OP_FLOW[op]
                if name in ("IFU", "IFC"):
                    then = run(states, pc + 1, dst, in_loop)
                    other = run(states, dst, dst + num, in_loop)
                    states = then | other
                    pc = dst + num
                    continue
                if name == "LOOP":
                    states = run(states, pc + 1, dst + 1, True)
                    pc = dst + 1
                    continue
                if name in ("CALL", "CALLC", "CALLU"):
                    sub = run(states, dst, dst + num, in_loop)
                    states = sub if name == "CALL" else (sub | states)
                elif name in ("JMPC", "JMPU") and dst > pc:
                    # taken: continue at dst; not taken: fall through
                    taken = run(states, dst, stop, in_loop)
                    return taken | run(states, pc + 1, stop, in_loop)
            pc += 1
        return states

    start = tuple([0] * 64)
    rest = run({start}, entry, n, False)
    finals.update(rest)
    return finals, loop_writes, budget[0] >= 0


def shader_checks(code, opdescs, entry, used_outputs, pos):
    """Shader rules over the uploaded binary (hardware pitfalls of docs/PORT_3DS_60FPS_PATH.md item 1.5):
    [documented] every output register component written exactly once on every path (a component never written on
    some path, or written twice, hangs the GPU; Azahar accepts both);
    [structure] two MOVA instructions in a row."""
    out = []
    S = "[structure] "
    D = "[documented] "
    for i in range(entry, len(code) - 1):
        if code[i] >> 26 == OP_END:
            break
        if code[i] >> 26 == OP_MOVA and code[i + 1] >> 26 == OP_MOVA:
            out.append((pos, S + "vertex shader has two MOVA instructions in a row (words %d and %d)" % (i, i + 1)))
    finals, loop_writes, complete = shader_path_counts(code, opdescs, entry)
    if not complete:
        out.append((pos, D + "vertex shader has too many paths to check (gave up after %d steps)" % PATH_BUDGET))
        return out
    for reg, mask in sorted(set(loop_writes)):
        out.append((pos, D + "vertex shader writes output o%d (.%s) inside a LOOP: the write count depends on the loop count"
                    % (reg, comp_str(mask))))
    if not finals:
        return out
    regs = set(used_outputs)
    for st in finals:
        for k, v in enumerate(st):
            if v:
                regs.add(k // 4)
    for reg in sorted(regs):
        for c in range(4):
            counts = {st[4 * reg + c] for st in finals}
            comp = "o%d.%s" % (reg, "xyzw"[c])
            if 0 in counts and len(finals) > 1 and counts != {0}:
                out.append((pos, D + "vertex shader output %s is written on some paths only" % comp))
            if 2 in counts:
                out.append((pos, D + "vertex shader output %s is written more than once on a path" % comp))
    return out


def comp_str(m):
    return "".join(c for i, c in enumerate("xyzw") if m >> i & 1) or "none"


class Mem:
    """The regions of a <stem>.mem file (gpudump.c): phys, virt, len (bytes dumped), alloc (the allocation size when
    known, else 0), kind (0 vertex arena, 1 index arena, 2 other buffer, 3 texture sample), data."""

    def __init__(self, path, txt=None):
        d = open(path, "rb").read()
        magic, n = struct.unpack_from("<II", d, 0)
        if magic != 0x314D454D:
            raise ValueError("%s: not a MEM1 file" % path)
        self.regions = []
        off = 8 + 20 * n
        for i in range(n):
            phys, virt, ln, alloc, kind = struct.unpack_from("<5I", d, 8 + 20 * i)
            self.regions.append((phys, virt, ln, alloc, kind, d[off : off + ln]))
            off += ln
        self.txt = {}
        if txt:
            for line in open(txt):
                if "=" in line:
                    k, v = line.strip().split("=", 1)
                    self.txt[k] = v
        lin = int(self.txt.get("linear_phys", "20000000"), 16)
        if "linear" in self.txt:
            a, b = (int(x, 16) for x in self.txt["linear"].split("-"))
            self.linear = (lin, lin + b - a)
        else:
            self.linear = (lin, lin + 0x2000000)

    def find(self, phys):
        """The region holding phys, or None: one that starts exactly there wins, then a buffer region over a texture
        sample."""
        best = None
        for r in self.regions:
            if r[0] == phys and r[4] != 3:
                return r
            if r[0] <= phys < r[0] + r[2]:
                if best is None or (best[4] == 3 and r[4] != 3):
                    best = r
        return best

    def read(self, phys, n):
        r = self.find(phys)
        if r is None or phys + n > r[0] + r[2]:
            return None
        return r[5][phys - r[0] : phys - r[0] + n]


ATTR_TYPE_SIZE = (1, 1, 2, 4)  # byte, ubyte, short, float
PAD_BYTES = {12: 4, 13: 8, 14: 12, 15: 16}
TEX_BPP = {"RGBA8": 32, "RGB8": 24, "RGB5A1": 16, "RGB565": 16, "RGBA4": 16, "LA8": 16, "HILO8": 16, "L8": 8, "A8": 8,
           "LA4": 8, "L4": 4, "A4": 4, "ETC1": 4, "ETC1A4": 8}
TEX_REGS = [(0x82, 0x84), (0x92, 0x94), (0x9A, 0x9C)]  # (DIM, LOD) of units 0-2; ADDR and TYPE are in TEX_UNITS


def attr_buffers(state):
    """[(buffer number, start phys, stride, extent in bytes of one vertex's attributes)] for the buffers a draw reads
    (ATTRIBBUFFERS_FORMAT_LOW/HIGH: 4 bits per attribute, type in bits 0-1 and components-1 in bits 2-3;
    ATTRIBBUFFERk_CONFIG1/2: 4-bit permutation entries, 12-15 are 4/8/12/16 bytes of padding, stride in bits 16-23 and
    the entry count in bits 28-31 of CONFIG2)."""
    base = (state.get(0x200, 0) << 3) & 0xFFFFFFFF
    lo, hi = state.get(0x201, 0), state.get(0x202, 0)
    fmts = []
    for a in range(12):
        v = (lo >> 4 * a if a < 8 else hi >> 4 * (a - 8)) & 0xF
        fmts.append(ATTR_TYPE_SIZE[v & 3] * ((v >> 2) + 1))
    out = []
    for b in range(12):
        c2 = state.get(0x205 + 3 * b, 0)
        count = c2 >> 28
        if count == 0:
            continue
        perm = state.get(0x204 + 3 * b, 0) | (c2 & 0xFFFF) << 32
        extent = sum(PAD_BYTES[n] if n >= 12 else fmts[n] for n in (perm >> 4 * k & 0xF for k in range(count)))
        out.append((b, (base + state.get(0x203 + 3 * b, 0)) & 0xFFFFFFFF, (c2 >> 16) & 0xFF, extent))
    return out


def tex_info(state, unit):
    ra, rt = TEX_UNITS[unit]
    rd, rl = TEX_REGS[unit]
    if ra not in state:
        return None
    dim = state.get(rd, 0)
    w, h = dim >> 16 & 0x7FF, dim & 0x7FF
    fmt = TEX_FORMATS.get(state.get(rt, 0) & 0xF, "format %d" % (state.get(rt, 0) & 0xF))
    levels = (state.get(rl, 0) >> 16 & 0xF) + 1  # LOD register bits 16-19: highest level
    size = sum(max(w >> lv, 1) * max(h >> lv, 1) * TEX_BPP.get(fmt, 32) // 8 for lv in range(levels))
    return {"unit": unit, "addr": (state[ra] << 3) & 0xFFFFFFFF, "w": w, "h": h, "fmt": fmt, "levels": levels, "size": size}


def draw_analysis(state, mem, n, pos, elements, info=None):
    """Data-dependent checks at draw n (a DRAWARRAYS or DRAWELEMENTS trigger). mem: Mem or None. info: a dict filled
    for --draws. Returns [(pos, message)]."""
    out = []
    nv = state.get(R_NUMVERTICES, 0)
    first = state.get(0x22A, 0)
    bufs = attr_buffers(state)
    D = "draw %d: " % n
    prim = (state.get(0x25E, 0) >> 8) & 3
    if info is not None:
        info.update(n=n, elements=elements, nv=nv, first=first, imin=None, imax=None, spans=[], tex=[])
    if nv and prim == 0 and nv % 3:
        out.append((pos, "[data] %sNUMVERTICES %d is not a multiple of 3 for a triangle draw" % (D, nv)))
    hi = first + nv - 1 if nv else None  # highest vertex fetched
    idxs = None
    if elements:
        cfg = state.get(0x227, 0)
        u16 = cfg >> 31
        ib = ((state.get(0x200, 0) << 3) + (cfg & 0x0FFFFFFF)) & 0xFFFFFFFF
        hi = None
        if mem is not None and nv:
            data = mem.read(ib, nv * (2 if u16 else 1))
            if data is None:
                out.append((pos, "[data] %sindex buffer %08X (%d x %d bytes) is in no dumped region" % (D, ib, nv, 2 if u16 else 1)))
            else:
                idxs = struct.unpack("<%d%s" % (nv, "H" if u16 else "B"), data)
                info and info.update(imin=min(idxs), imax=max(idxs))
                hi = first + max(idxs)
    elif info is not None:
        info.update(imin=first, imax=first + nv - 1)
    for b, start, stride, extent in bufs:
        if stride < extent:
            out.append((pos, "[data] %sbuffer %d: stride %d is smaller than its attributes (%d bytes)" % (D, b, stride, extent)))
        need = start + hi * stride + extent if hi is not None else start
        r = mem.find(start) if mem is not None else None
        if mem is not None and r is None:
            out.append((pos, "[data] %sbuffer %d at %08X is in no dumped region" % (D, b, start)))
        # where the buffer really ends: the arenas have their size; a stream segment has its linearGetSize when the
        # buffer starts at the allocation start; otherwise unknown
        end = r[0] + r[3] if r is not None and r[3] else None
        avail = None if end is None or stride == 0 else (end - start) // stride
        if info is not None:
            info["spans"].append((b, start, stride, extent, need, end, avail))
        if hi is not None and end is not None and need > end:
            out.append((pos, "[data] %sbuffer %d (%08X, stride %d, %s): vertex %d needs bytes up to %08X but the allocation ends at %08X (%d vertices available)"
                        % (D, b, start, stride, "vertex arena" if r[4] == 0 else "stream", hi, need, end, avail)))
    cfg = state.get(R_TEX_CONFIG, 0)
    lin_a, lin_b = mem.linear if mem is not None else (0x20000000, 0x30000000)
    for unit in range(3):
        if not cfg >> unit & 1:
            continue
        t = tex_info(state, unit)
        if t is None or t["addr"] == 0:
            continue
        if info is not None:
            info["tex"].append(t)
        if not 8 <= t["w"] <= 1024 or not 8 <= t["h"] <= 1024:
            out.append((pos, "[limit] %stexture unit %d: %dx%d is outside 8..1024" % (D, unit, t["w"], t["h"])))
        if t["w"] & (t["w"] - 1) or t["h"] & (t["h"] - 1):
            out.append((pos, "[limit] %stexture unit %d: %dx%d is not a power of two" % (D, unit, t["w"], t["h"])))
        a, e = t["addr"], t["addr"] + t["size"]
        if not (lin_a <= a and e <= lin_b) and not (VRAM[0] <= a and e <= VRAM[1]):
            out.append((pos, "[limit] %stexture unit %d (%s %dx%d, %d levels): %08X..%08X is outside the linear heap %08X-%08X and VRAM"
                        % (D, unit, t["fmt"], t["w"], t["h"], t["levels"], a, e, lin_a, lin_b)))
        if a % 128:
            out.append((pos, "[guess] %stexture unit %d (%s) base %08X is not 128-byte aligned" % (D, unit, t["fmt"], a)))
    if mem is not None and (idxs is not None or not elements):
        out.extend(vertex_value_checks(state, mem, n, pos, idxs, first))
    return out


def rule_checks(state, shader, pos, tag_prefix=""):
    """Checks at a draw trigger. state: register id -> last value written. shader: dict with the vertex shader's
    uploaded code and operand descriptors. Returns [(pos, message)]."""
    out = []
    # documented: empty scissor (PORT_3DS_PLAN.md "Hardware hangs that Azahar does not show")
    mode = state.get(R_SC_MODE, 0) & 3
    if mode and R_SC_POS in state and R_SC_DIM in state:
        p, d = state[R_SC_POS], state[R_SC_DIM]
        x0, y0, x1, y1 = p & 0xFFFF, p >> 16 & 0xFFFF, d & 0xFFFF, d >> 16 & 0xFFFF
        if x1 < x0 or y1 < y0:
            out.append((pos, "[documented] empty scissor at the draw: x %d..%d, y %d..%d (mode %d)" % (x0, x1, y0, y1, mode)))
        elif x1 >= 0x8000 or y1 >= 0x8000:
            out.append((pos, "[documented] scissor right/bottom wrapped below 0 (an empty scissor given as right=0 or bottom=0): x %d..%d, y %d..%d" % (x0, x1, y0, y1)))
    # documented: empty viewport
    for name, rw, ri in (("width", R_VP_W, R_VP_INVW), ("height", R_VP_H, R_VP_INVH)):
        if rw in state:
            v = f24(state[rw])
            if v <= 0.0:
                out.append((pos, "[documented] empty viewport at the draw: %s/2 = %g (%s = 0x%06X)" % (name, v, REG_NAMES[rw], state[rw] & 0xFFFFFF)))
            elif ri in state and f31_nonfinite(state[ri]):
                out.append((pos, "[documented] viewport %s inverse is not finite (0x%08X)" % (name, state[ri])))
    # documented: zero-vertex draw
    if R_NUMVERTICES in state and state[R_NUMVERTICES] == 0:
        out.append((pos, "[documented] draw with NUMVERTICES = 0"))
    # documented: texture base alignment per format
    cfg = state.get(R_TEX_CONFIG, 0)
    for unit, (ra, rt) in enumerate(TEX_UNITS):
        if not cfg >> unit & 1 or ra not in state or rt not in state or state[ra] == 0:
            continue
        fmt = TEX_FORMATS.get(state[rt] & 0xF, "format %d" % (state[rt] & 0xF))
        base = (state[ra] << 3) & 0xFFFFFFFF
        if fmt in TEX_ALIGN_PROBE:
            al, tag = TEX_ALIGN_PROBE[fmt], "[probe]"
        elif fmt in TEX_ALIGN_DOCUMENTED:
            al, tag = TEX_ALIGN_DOCUMENTED[fmt], "[documented]"
        else:
            continue
        if base % al:
            out.append((pos, "%s texture unit %d (%s) base %08X is not %d-byte aligned" % (tag, unit, fmt, base, al)))
    # documented: vertex shader outputs must be written in full (PORT_3DS_PLAN.md, STAR3D_NOTES.md)
    if shader.get("code"):
        writes = shader_output_writes(shader["code"], shader["opdescs"], state.get(R_VSH_ENTRY, 0) & 0xFFFF)
        for reg, mask in sorted(writes.items()):
            if mask != 0xF:
                out.append((pos, "[documented] vertex shader writes output o%d as .%s only (every output must be written in full, .xyzw)" % (reg, comp_str(mask))))
        used = state.get(REG["SH_OUTMAP_TOTAL"], 0) & 0xF
        for i in range(min(used, len(R_OUTMAP_O))):
            if i in writes:
                continue
            if state.get(R_OUTMAP_O[i], 0x1F1F1F1F) != 0x1F1F1F1F:
                out.append((pos, "[documented] output map o%d is used but the vertex shader never writes it" % i))
    out.extend(probe_rules(state, shader, pos))
    return out


def attr_layout(state):
    """The attribute loader setup at a draw: (attribute count, fixed mask, [(buffer, stride, [(attr, offset, bytes)],
    end)]). Offsets as the vertex loader takes them: each attribute starts at a multiple of its element size
    (Azahar's vertex loader does the same); padding entries 12-15 add 4/8/12/16 bytes."""
    lo, hi = state.get(0x201, 0), state.get(0x202, 0)
    nattr = (hi >> 28) + 1
    fixed = (hi >> 16) & 0xFFF
    bufs = []
    for b in range(12):
        c2 = state.get(0x205 + 3 * b, 0)
        count = c2 >> 28
        if count == 0:
            continue
        perm = state.get(0x204 + 3 * b, 0) | (c2 & 0xFFFF) << 32
        off, items = 0, []
        for k in range(count):
            e = perm >> 4 * k & 0xF
            if e >= 12:
                off += PAD_BYTES[e]
                continue
            v = (lo >> 4 * e if e < 8 else hi >> 4 * (e - 8)) & 0xF
            es, ne = ATTR_TYPE_SIZE[v & 3], (v >> 2) + 1
            off = (off + es - 1) // es * es
            items.append((e, off, es * ne))
            off += es * ne
        bufs.append((b, (c2 >> 16) & 0xFF, items, off))
    return nattr, fixed, bufs


def structure_checks(state, pos, elements):
    """[structure] checks at a draw trigger: the loader and draw registers against each other and against the
    sequences citro3d writes (C3D_DrawArrays / C3D_DrawElements / C3Di_UpdateContext). Not confirmed as hangs on
    hardware; each is a state the PICA has no defined behaviour for. Registers a list never wrote are not checked."""
    out = []
    S = "[structure] "
    if 0x202 in state:
        nattr, fixed, bufs = attr_layout(state)
        if 0x2B9 in state and (state[0x2B9] & 0xF) != nattr - 1:
            out.append((pos, S + "VSH_INPUTBUFFER_CONFIG says %d inputs, ATTRIBBUFFERS_FORMAT_HIGH %d attributes"
                        % ((state[0x2B9] & 0xF) + 1, nattr)))
        if 0x242 in state and (state[0x242] & 0xF) != nattr - 1:
            out.append((pos, S + "VSH_NUM_ATTR says %d, ATTRIBBUFFERS_FORMAT_HIGH %d attributes"
                        % ((state[0x242] & 0xF) + 1, nattr)))
        loaded = {}
        for b, start, stride, extent in attr_buffers(state):
            if stride and stride != extent:
                out.append((pos, S + "attribute buffer %d: ATTRIBBUFFER%d_CONFIG2 stride %d differs from the sum of its attribute "
                            "sizes %d (per its permutation, padding entries included)" % (b, b, stride, extent)))
        for b, stride, items, end in bufs:
            if stride == 0:
                out.append((pos, S + "attribute buffer %d: stride 0" % b))
            elif end > stride:
                out.append((pos, S + "attribute buffer %d: its attributes end at byte %d (aligned as the loader does), "
                            "past the stride %d" % (b, end, stride)))
            for e, off, n in items:
                if e >= nattr:
                    out.append((pos, S + "attribute buffer %d loads attribute %d of %d" % (b, e, nattr)))
                if fixed >> e & 1:
                    out.append((pos, S + "attribute %d is both fixed and loaded by buffer %d" % (e, b)))
                if e in loaded:
                    out.append((pos, S + "attribute %d loaded by buffers %d and %d" % (e, loaded[e], b)))
                loaded[e] = b
        if bufs:
            for e in range(nattr):
                if not fixed >> e & 1 and e not in loaded:
                    out.append((pos, S + "attribute %d is neither fixed nor loaded by a buffer" % e))
    if 0x245 in state and state[0x245] & 1:
        out.append((pos, S + "draw trigger in configuration mode (START_DRAW_FUNC0 bit 0 is 1)"))
    if elements:
        cfg = state.get(0x227, 0)
        if cfg >> 31 and cfg & 1:
            out.append((pos, S + "16-bit index buffer at an odd offset (INDEXBUFFER_CONFIG %08X)" % cfg))
        prim = (state.get(0x25E, 0) >> 8) & 3
        nv = state.get(R_NUMVERTICES, 0)
        if prim == 3 and 0x229 in state:
            if not state[0x229] & 0x100:
                out.append((pos, S + "geometry-primitive draw without GEOSTAGE_CONFIG bit 8 (C3D_DrawElements sets it)"))
            if nv % 3:
                out.append((pos, S + "geometry-primitive (triangle) draw of %d indices, not a multiple of 3" % nv))
    return out


def list_checks(cmds):
    """[structure] checks over the whole list: VTX_FUNC (post-vertex cache clear) between draws, fixed-attribute
    writes of three words, immediate-mode vertices complete, and non-finite uniform / fixed-attribute values."""
    out = []
    S = "[structure] "
    state = {}
    vtx_func_since = True
    ndraw = 0
    fix = None  # [pos, words] of a fixed-attribute write (index 0..11)
    imm = None  # [pos, words, inputs] of an immediate-mode vertex submission (index 0xF)
    umode32, ubuf = True, []
    for c in cmds:
        if c.reg < 0:
            continue
        if c.reg in (R_DRAWARRAYS, R_DRAWELEMENTS):
            if not vtx_func_since:
                out.append((c.pos, S + "draw %d: no VTX_FUNC write since the draw before (citro3d writes one after each draw)" % ndraw))
            vtx_func_since = False
            ndraw += 1
        if c.reg == 0x231:
            vtx_func_since = True
        if c.reg not in (0x232, 0x233, 0x234, 0x235):
            if fix is not None and fix[1] != 3:
                out.append((fix[0], S + "fixed attribute write of %d words (3 expected)" % fix[1]))
            fix = None
            if imm is not None:
                if imm[1] % (3 * imm[2]):
                    out.append((imm[0], S + "immediate-mode submission of %d words: not whole vertices of %d inputs" % (imm[1], imm[2])))
                imm = None
        for k, v in enumerate(c.params):
            r = c.reg + (k if c.consec else 0)
            if c.mask == 0:
                continue
            if r == 0x232:
                if fix is not None and fix[1] != 3:
                    out.append((fix[0], S + "fixed attribute write of %d words (3 expected)" % fix[1]))
                if v & 0xF == 0xF:
                    imm, fix = [c.pos, 0, (state.get(0x2B9, 0) & 0xF) + 1], None
                else:
                    fix = [c.pos, 0]
                    if (v & 0xF) > 11:
                        out.append((c.pos, S + "FIXEDATTRIB_INDEX %d (0..11 or 15)" % (v & 0xF)))
            elif 0x233 <= r <= 0x235:
                if imm is not None:
                    imm[1] += 1
                elif fix is not None:
                    fix[1] += 1
                    fix.append(v)
                    if fix[1] == 3:
                        a = fix[4] | fix[3] << 32 | fix[2] << 64  # first word holds the highest component (w)
                        if any((a >> (24 * j) >> 16) & 0x7F == 0x7F for j in range(4)):
                            out.append((c.pos, S + "fixed attribute value is not finite (float24 %024X)" % a))
            elif r == 0x2C0:
                umode32, ubuf = bool(v >> 31), []
            elif 0x2C1 <= r <= 0x2C8:
                ubuf.append(v)
                if umode32 and len(ubuf) == 4:
                    if any((w >> 23) & 0xFF == 0xFF for w in ubuf):
                        out.append((c.pos, S + "vertex shader float uniform is not finite (%s)" % " ".join("%08X" % w for w in ubuf)))
                    ubuf = []
                elif not umode32 and len(ubuf) == 3:
                    a = ubuf[0] | ubuf[1] << 32 | ubuf[2] << 64
                    if any((a >> (24 * j) >> 16) & 0x7F == 0x7F for j in range(4)):
                        out.append((c.pos, S + "vertex shader float24 uniform is not finite (%024X)" % a))
                    ubuf = []
            keep = sum(0xFF << (8 * b) for b in range(4) if not c.mask >> b & 1)
            state[r] = (state.get(r, 0) & keep) | (v & ~keep & 0xFFFFFFFF)
    return out


def vertex_value_checks(state, mem, n, pos, idxs, first):
    """[data] with a memory dump: float attributes of the fetched vertices that are NaN or infinite."""
    out = []
    if mem is None:
        return out
    nattr, fixed, bufs = attr_layout(state)
    lo, hi = state.get(0x201, 0), state.get(0x202, 0)
    base = (state.get(0x200, 0) << 3) & 0xFFFFFFFF
    verts = sorted(set(first + i for i in idxs)) if idxs is not None else range(first, first + state.get(R_NUMVERTICES, 0))
    for b, stride, items, end in bufs:
        start = (base + state.get(0x203 + 3 * b, 0)) & 0xFFFFFFFF
        for e, off, nbytes in items:
            v = (lo >> 4 * e if e < 8 else hi >> 4 * (e - 8)) & 0xF
            if v & 3 != 3:
                continue
            bad = 0
            for vi in verts:
                data = mem.read(start + vi * stride + off, nbytes)
                if data is None:
                    continue
                for w in struct.unpack("<%dI" % (nbytes // 4), data):
                    if (w >> 23) & 0xFF == 0xFF:
                        bad += 1
            if bad:
                out.append((pos, "[data] draw %d: buffer %d attribute %d: %d float components are NaN or infinite" % (n, b, e, bad)))
    return out


# Rules the probe confirmed on the New 3DS go here, each as a function (state, shader, pos) -> [(pos, "[probe] ...")].
# docs/archive/PORT_3DS_GPU_RULES.md lists the cases to turn into rules. None are confirmed yet.
PROBE_RULES = []


def probe_rules(state, shader, pos):
    out = []
    for rule in PROBE_RULES:
        out.extend(rule(state, shader, pos))
    return out


CMDLIST_MAX_BYTES = 2 << 20  # the command buffer the port allocates


def size_checks(cmds):
    """[structure] the command list must fit the 2 MiB command buffer: 4 bytes per word, padding included."""
    if not cmds:
        return []
    end = max(c.pos + 2 + max(len(c.params) - 1, 0) + ((len(c.params) - 1) & 1) for c in cmds if c.reg >= 0)
    nbytes = 4 * end
    if nbytes > CMDLIST_MAX_BYTES:
        return [(cmds[0].pos, "[structure] command list is %d words (%d bytes), over the 2 MiB command buffer (%d bytes)"
                 % (end, nbytes, CMDLIST_MAX_BYTES))]
    return []


def gx_ring_fills(txt_path):
    """[(call number, [8 hex args])] of the MemoryFill lines of the hang .txt's GX ring (plat/gpudump.c gxr_dump)."""
    out = []
    for line in open(txt_path):
        if line.startswith("gx") and " MemoryFill " in line and ":" in line:
            head, args = line.rsplit(":", 1)
            try:
                a = [int(x, 16) for x in args.split()]
                n = int(head.split()[0][2:])
            except ValueError:
                continue
            if len(a) == 8:
                out.append((n, a))
    return out


def fill_checks(cmds, txt_path):
    """[structure] a GX_MemoryFill that fills only the depth buffer (a depth-only fill hangs the GPU). The GX ring of
    the hang .txt gives the fill addresses (CPU virtual); the list gives the colour and depth buffer addresses."""
    if not txt_path or not os.path.exists(txt_path):
        return []
    fills = gx_ring_fills(txt_path)
    if not fills:
        return []
    txt = {}
    for line in open(txt_path):
        if "=" in line and " " not in line.split("=", 1)[0]:
            k, v = line.strip().split("=", 1)
            txt[k] = v
    lin_phys = int(txt.get("linear_phys", "20000000"), 16)
    lin_virt = int(txt["linear"].split("-")[0], 16) if "linear" in txt else 0x14000000

    def phys(v):
        if 0x1F000000 <= v < 0x1F600000:
            return v - 0x1F000000 + 0x18000000
        if lin_virt <= v < lin_virt + 0x10000000:
            return v - lin_virt + lin_phys
        return None

    color, depth = set(), set()
    for c in cmds:
        if c.reg < 0 or c.mask == 0:
            continue
        for k, v in enumerate(c.params):
            r = c.reg + (k if c.consec else 0)
            if r == REG["COLORBUFFER_LOC"] and v:
                color.add(v << 3 & 0xFFFFFFFF)
            elif r == REG["DEPTHBUFFER_LOC"] and v:
                depth.add(v << 3 & 0xFFFFFFFF)
    out = []
    for n, a in fills:
        used = [phys(s) for s, e in ((a[0], a[2]), (a[4], a[6])) if s]
        if not used:
            continue
        kinds = {"depth" if p in depth else "colour" if p in color else "other" for p in used}
        if kinds == {"depth"}:
            out.append((0, "[structure] gx%d MemoryFill fills only a depth buffer (%s): a depth-only memory fill hangs the GPU "
                        "(fill the colour buffer in the same call)" % (n, ", ".join("%08X" % p for p in used))))
    return out


def load_shbin(path):
    """The vertex shader code and operand descriptors of a picasso .shbin (DVLB / DVLP / DVLE). Returns a shader dict
    with "entry", the main procedure's word offset (DVLE 0), too."""
    d = open(path, "rb").read()
    if d[:4] != b"DVLB":
        raise ValueError("%s: not a DVLB file" % path)
    n = struct.unpack_from("<I", d, 4)[0]
    offs = struct.unpack_from("<%dI" % n, d, 8)
    dvlp = 8 + 4 * n
    code_off, ncode, opd_off, nopd = struct.unpack_from("<4I", d, dvlp + 8)
    code = list(struct.unpack_from("<%dI" % ncode, d, dvlp + code_off))
    opdescs = [struct.unpack_from("<I", d, dvlp + opd_off + 8 * i)[0] for i in range(nopd)]
    entry = struct.unpack_from("<I", d, offs[0] + 8)[0] if n else 0
    return {"code": code, "opdescs": opdescs, "entry": entry}


def collect_shader(cmds):
    """The vertex shader code and operand descriptors a list uploads (citro3d uploads a shader binary once, so most
    lists of a run carry no code: take it from the list that does)."""
    shader = {"code": [], "opdescs": []}
    check(cmds, shader, collect_only=True)
    return shader


def check(cmds, shader=None, collect_only=False, mem=None, draws=None, data=True):
    findings = []
    attr_base = None  # ATTRIBBUFFERS_LOC as a physical address
    state = {}
    if shader is None:
        shader = {"code": [], "opdescs": []}
    code_idx = opd_idx = ndraw = 0
    for c in cmds:
        if c.reg < 0:
            findings.extend((c.pos, b) for b in c.bad)
            continue
        # register state and shader uploads, for the draw-time rules
        for k, v in enumerate(c.params):
            r = c.reg + (k if c.consec else 0)
            if c.mask == 0:
                continue
            if r == R_VSH_CODE_CFG:
                code_idx = v & 0xFFF
            elif r == R_VSH_OPD_CFG:
                opd_idx = v & 0xFF
            elif R_VSH_CODE_DATA <= r < R_VSH_CODE_DATA + 8:
                while len(shader["code"]) <= code_idx:
                    shader["code"].append(0)
                shader["code"][code_idx] = v
                code_idx += 1
            elif R_VSH_OPD_DATA <= r < R_VSH_OPD_DATA + 8:
                while len(shader["opdescs"]) <= opd_idx:
                    shader["opdescs"].append(0)
                shader["opdescs"][opd_idx] = v
                opd_idx += 1
            else:
                keep = sum(0xFF << (8 * b) for b in range(4) if not c.mask >> b & 1)  # byte mask: unwritten bytes stay
                state[r] = (state.get(r, 0) & keep) | (v & ~keep & 0xFFFFFFFF)
        if collect_only:
            continue
        if c.reg in (R_DRAWARRAYS, R_DRAWELEMENTS):
            findings.extend((p, "%s  (draw %d)" % (m, ndraw)) for p, m in rule_checks(state, shader, c.pos))
            findings.extend((p, "%s  (draw %d)" % (m, ndraw)) for p, m in structure_checks(state, c.pos, c.reg == R_DRAWELEMENTS))
            info = {} if draws is not None else None
            if data:
                findings.extend(draw_analysis(state, mem, ndraw, c.pos, c.reg == R_DRAWELEMENTS, info))
            if draws is not None:
                draws.append(info)
            ndraw += 1
        for b in c.bad:
            findings.append((c.pos, b))
        if c.mask == 0:
            findings.append((c.pos, "byte mask 0: the write does nothing (%s)" % reg_label(c.reg)))
        for k in c.span():
            if name_of(k) is None:
                findings.append((c.pos, "unknown register 0x%04X%s" % (k, " (in a consecutive write from 0x%04X)" % c.reg if k != c.reg else "")))
        if c.reg + (len(c.params) if c.consec else 1) > REG_MAX:
            findings.append((c.pos, "register span 0x%04X..0x%04X goes past the register file (0x%X)" % (c.reg, c.reg + len(c.params) - 1, REG_MAX)))
        for k, v in enumerate(c.params):
            r = c.reg + (k if c.consec else 0)
            if r in ADDR_REGS:
                v_addr = v << 3 & 0xFFFFFFFF
                if v == 0:
                    continue
                if v_addr % ADDR_REGS[r]:
                    findings.append((c.pos, "%s = %08X: address %08X is not %d-byte aligned" % (name_of(r), v, v_addr, ADDR_REGS[r])))
                if not (in_range(v_addr, LINEAR) or in_range(v_addr, VRAM)):
                    findings.append((c.pos, "%s = %08X: address %08X is outside linear memory and VRAM" % (name_of(r), v, v_addr)))
            if r == NAME_TO_ID.get("ATTRIBBUFFERS_LOC"):
                attr_base = (v << 3) & 0xFFFFFFFF
            if r in ATTR_OFFSET_REGS:
                if v % 16:
                    findings.append((c.pos, "%s = %08X: attribute buffer offset is not 16-byte aligned" % (name_of(r), v)))
                if attr_base is not None and v:
                    eff = (attr_base + v) & 0xFFFFFFFF
                    if not (in_range(eff, LINEAR) or in_range(eff, VRAM)):
                        findings.append((c.pos, "%s = %08X: attribute buffer at %08X (base %08X + offset) is outside linear memory and VRAM" % (name_of(r), v, eff, attr_base)))
            if IDXBUF is not None and r == IDXBUF:
                off = v & 0x0FFFFFFF
                if off & 1 and not (v >> 31):
                    findings.append((c.pos, "INDEXBUFFER_CONFIG = %08X: odd offset for 8-bit indices is fine, for 16-bit not (format bit 31 is 0)" % v))
    if not collect_only:
        findings.extend(list_checks(cmds))
        findings.extend(size_checks(cmds))
        if shader.get("code"):
            used = state.get(REG["SH_OUTMAP_TOTAL"], 0) & 0xF
            used_regs = [i for i in range(min(used, len(R_OUTMAP_O))) if state.get(R_OUTMAP_O[i], 0x1F1F1F1F) != 0x1F1F1F1F]
            end_pos = cmds[-1].pos if cmds else 0
            entry = state[R_VSH_ENTRY] & 0xFFFF if R_VSH_ENTRY in state else shader.get("entry", 0)
            findings.extend(shader_checks(shader["code"], shader["opdescs"], entry, used_regs, end_pos))
    return findings


def reg_label(r):
    return "%s(0x%04X)" % (name_of(r) or "UNKNOWN", r)


def fmt_cmd(c):
    if c.reg < 0:
        return "@%d: <truncated> %s" % (c.pos, " ".join("%08X" % p for p in c.params))
    vals = " ".join("%08X" % p for p in c.params[:8])
    if len(c.params) > 8:
        vals += " ... (+%d)" % (len(c.params) - 8)
    return "@%d: %-34s mask %X%s  %s" % (c.pos, reg_label(c.reg), c.mask, " consec" if c.consec else "", vals)


def summary(cmds):
    draws = sum(1 for c in cmds if c.reg in (NAME_TO_ID.get("DRAWARRAYS"), NAME_TO_ID.get("DRAWELEMENTS")))
    return "%d commands, %d draw triggers" % (len(cmds), draws)


def key(c, with_addr):
    params = list(c.params)
    if not with_addr and c.reg in ADDR_REGS:
        params = ["<addr>" if p else 0 for p in params]
    return (c.reg, c.mask, c.consec, tuple(params))


def enc(reg, params, mask=0xF, consec=False):
    """Encodes one command (first parameter, header, extra parameters, padding)."""
    extra = len(params) - 1
    w = [params[0], (int(consec) << 31) | (mask << 16) | (extra << 20) | reg] + list(params[1:])
    if extra & 1:
        w.append(0)
    return w


def self_test():
    """Builds small lists and checks that each rule fires on the bad one and stays quiet on the good one."""
    N = REG
    draw = enc(N["DRAWARRAYS"], [1])
    nv = lambda n: enc(N["NUMVERTICES"], [n])
    f = lambda words: [m for _, m in check(decode(words), data=False)]
    n_fail = 0

    def expect(name, words, needle):
        nonlocal n_fail
        msgs = f(words)
        hit = [m for m in msgs if needle in m]
        ok = bool(hit) if needle else not any(m.startswith("[") for m in msgs)
        print("  %-34s %s%s" % (name, "ok" if ok else "FAIL", "" if ok else "  got %r" % msgs))
        n_fail += not ok

    sc = lambda x0, y0, x1, y1: enc(N["SCISSORTEST_MODE"], [3, y0 << 16 | x0, y1 << 16 | x1], consec=True)
    expect("scissor 0..63 (good)", sc(0, 0, 63, 63) + nv(3) + draw, "")
    expect("scissor width 0", sc(32, 0, 31, 63) + nv(3) + draw, "[documented] empty scissor")
    expect("scissor height 0", sc(0, 32, 63, 31) + nv(3) + draw, "[documented] empty scissor")
    expect("scissor right = 0 wrapped", sc(0, 0, 0xFFFF, 63) + nv(3) + draw, "[documented] scissor right/bottom wrapped")
    vp = lambda w: enc(N["VIEWPORT_WIDTH"], [w, 0x3A000000, 0x440000, 0x3A000000], consec=True)
    expect("viewport 32 x 32 (good)", vp(0x440000) + nv(3) + draw, "")
    expect("viewport width 0", vp(0) + nv(3) + draw, "[documented] empty viewport")
    expect("zero-vertex draw", nv(0) + draw, "[documented] draw with NUMVERTICES = 0")
    expect("one-vertex draw (no rule yet)", nv(1) + draw, "")
    tex = lambda fmt, addr: (enc(N["TEXUNIT_CONFIG"], [1]) + enc(N["TEXUNIT0_ADDR1"], [addr >> 3]) +
                             enc(N["TEXUNIT0_TYPE"], [fmt]))
    expect("RGB565 base 128-aligned (good)", tex(3, 0x20000080) + nv(3) + draw, "")
    expect("RGB565 base 16-aligned", tex(3, 0x20000010) + nv(3) + draw, "[documented] texture unit 0 (RGB565)")
    expect("RGBA8 base 8-aligned (good)", tex(0, 0x20000008) + nv(3) + draw, "")
    # shader: MOV o1, r0 with destination mask xyz / xyzw (operand descriptor 0)
    def shader(mask):
        mov = 0x13 << 26 | 1 << 21
        return (enc(N["VSH_CODETRANSFER_CONFIG"], [0]) + enc(N["VSH_CODETRANSFER_DATA"], [mov, 0x21 << 26]) +
                enc(N["VSH_OPDESCS_CONFIG"], [0]) + enc(N["VSH_OPDESCS_DATA"], [mask]))
    expect("output written .xyzw (good)", shader(0xF) + nv(3) + draw, "")
    expect("output written .xyz only", shader(0xE) + nv(3) + draw, "[documented] vertex shader writes output o1 as .xyz only")
    expect("output written .xy only", shader(0xC) + nv(3) + draw, "as .xy only")
    # attribute loader: 2 attributes (float3 position, ubyte4 colour) in buffer 0, stride 16; counts in 0x2B9 / 0x242
    def attrs(n_in=1, stride=16, perm=0x10, count=2, fixed=0xFFC, n_attr=2):
        return (enc(0x201, [0x0000000D << 4 | 0xB, (n_attr - 1) << 28 | fixed << 16], consec=True) +
                enc(0x2B9, [0xA0000000 | n_in], mask=0xB) + enc(0x242, [n_in]) +
                enc(0x203, [0, perm, count << 28 | stride << 16], consec=True))
    expect("attributes float3+ubyte4 (good)", attrs() + nv(3) + draw, "")
    expect("input count != attributes", attrs(n_in=2) + nv(3) + draw, "[structure] VSH_INPUTBUFFER_CONFIG says 3 inputs")
    expect("stride smaller than attributes", attrs(stride=12) + nv(3) + draw, "past the stride 12")
    expect("stride 0", attrs(stride=0) + nv(3) + draw, "[structure] attribute buffer 0: stride 0")
    expect("attribute not loaded", attrs(perm=0x0, count=1) + nv(3) + draw, "attribute 1 is neither fixed nor loaded")
    expect("attribute fixed and loaded", attrs(fixed=0xFFE) + nv(3) + draw, "attribute 1 is both fixed and loaded")
    elem = enc(N["DRAWELEMENTS"], [1])
    geo = enc(0x25E, [0x300], mask=2) + enc(0x229, [0x100], mask=2)
    expect("triangles of 6 indices (good)", geo + nv(6) + elem, "")
    expect("triangles of 4 indices", geo + nv(4) + elem, "not a multiple of 3")
    expect("u16 indices at an odd offset", enc(0x227, [0x80000001]) + nv(3) + elem, "16-bit index buffer at an odd offset")
    expect("draw in configuration mode", enc(0x245, [1], mask=1) + nv(3) + draw, "configuration mode")
    vf = enc(0x231, [1])
    expect("VTX_FUNC between draws (good)", nv(3) + draw + vf + draw + vf, "")
    expect("no VTX_FUNC between draws", nv(3) + draw + draw, "no VTX_FUNC write since the draw before")
    fx = lambda words: enc(0x232, [1]) + enc(0x233, words, consec=True)
    expect("fixed attribute of 3 words (good)", fx([0x3F0000, 0, 0]) + nv(3) + draw, "")
    expect("fixed attribute of 2 words", fx([0, 0]) + nv(3) + draw, "fixed attribute write of 2 words")
    expect("fixed attribute NaN (w)", fx([0x7F000000, 0, 0]) + nv(3) + draw, "fixed attribute value is not finite")
    un = lambda w: enc(0x2C0, [0x80000000]) + enc(0x2C1, w)
    expect("uniform finite (good)", un([0x3F800000, 0, 0, 0]) + nv(3) + draw, "")
    expect("uniform NaN", un([0x7FC00000, 0, 0, 0]) + nv(3) + draw, "float uniform is not finite")
    # --- hardware pitfall rules (docs/PORT_3DS_60FPS_PATH.md item 1.5)
    expect("stride = sum of sizes (good)", attrs(stride=16) + nv(3) + draw, "")
    expect("stride larger than the sum", attrs(stride=20) + nv(3) + draw, "stride 20 differs from the sum of its attribute sizes 16")
    expect("stride smaller than the sum", attrs(stride=12) + nv(3) + draw, "stride 12 differs from the sum of its attribute sizes 16")
    # padding entry (0xD = 8 bytes) in the permutation counts into the sum
    expect("stride with padding (good)", attrs(perm=0xD10, count=3, stride=24) + nv(3) + draw, "")
    expect("stride ignores padding", attrs(perm=0xD10, count=3, stride=16) + nv(3) + draw, "stride 16 differs from the sum of its attribute sizes 24")

    def code(words, opds=(0xF,)):
        """Uploads shader words and operand descriptors (destination mask in bits 0-3, bit 3 = x)."""
        return (enc(N["VSH_CODETRANSFER_CONFIG"], [0]) + enc(N["VSH_CODETRANSFER_DATA"], list(words)) +
                enc(N["VSH_OPDESCS_CONFIG"], [0]) + enc(N["VSH_OPDESCS_DATA"], list(opds)))

    mov = lambda dest, desc=0: 0x13 << 26 | dest << 21 | desc
    mova = 0x12 << 26
    end = 0x22 << 26
    ifu = lambda dst, num: 0x27 << 26 | dst << 10 | num
    jmpu = lambda dst: 0x2D << 26 | dst << 10 | 1
    expect("output written once (good)", code([mov(1), mov(2), end]) + nv(3) + draw, "")
    expect("output written twice", code([mov(1), mov(1), end]) + nv(3) + draw, "o1.x is written more than once on a path")
    expect("write in only one arm of IFU", code([ifu(2, 0), mov(1), end]) + nv(3) + draw, "o1.x is written on some paths only")
    expect("write in both arms of IFU (good)", code([ifu(2, 1), mov(1), mov(1), end]) + nv(3) + draw, "")
    expect("IFU arm writes, then a write after", code([ifu(2, 1), mov(1), mov(1), mov(1), end]) + nv(3) + draw, "written more than once")
    expect("early JMPU skips the write", code([jmpu(3), mov(1), end, end]) + nv(3) + draw, "written on some paths only")
    expect("write inside a LOOP", code([0x29 << 26 | 1 << 10, mov(1), end]) + nv(3) + draw, "inside a LOOP")
    expect("two MOVA in a row", code([mova, mova, mov(1), end]) + nv(3) + draw, "two MOVA instructions in a row")
    expect("MOVA, MOV, MOVA (good)", code([mova, mov(1), mova, end]) + nv(3) + draw, "")
    big = []
    for i in range(262145):  # 2 words each: 524290 words = 2 MiB + 8 bytes
        big += enc(N["VIEWPORT_WIDTH"], [0x440000])
    expect("command list over 2 MiB", big + nv(3) + draw, "over the 2 MiB command buffer")
    expect("command list of 1000 words (good)", big[:1000] + nv(3) + draw, "")

    # depth-only memory fill in the GX ring of a hang .txt
    import tempfile
    cl = decode(enc(N["COLORBUFFER_LOC"], [0x20100000 >> 3]) + enc(N["DEPTHBUFFER_LOC"], [0x20200000 >> 3]))
    ring = "linear=14000000-16000000\nlinear_phys=20000000\ngxring_calls=1\n"
    fill = "gx0 t=1.000 ms rec=5 MemoryFill buf0,val0,end0,ctl0,buf1,val1,end1,ctl1: %08x 00000000 %08x 00000201 %08x 00000000 %08x 00000201\n"
    for name, line, want in (("depth-only fill (buf1 empty)", fill % (0x14200000, 0x14300000, 0, 0), True),
                             ("depth-only fill (buf0 empty)", fill % (0, 0, 0x14200000, 0x14300000), True),
                             ("colour + depth fill (good)", fill % (0x14100000, 0x14200000, 0x14200000, 0x14300000), False),
                             ("colour-only fill (good)", fill % (0x14100000, 0x14200000, 0, 0), False)):
        with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False) as t:
            t.write(ring + line)
        got = fill_checks(cl, t.name)
        os.unlink(t.name)
        ok = bool(got) == want and (not want or "fills only a depth buffer" in got[0][1])
        print("  %-34s %s%s" % (name, "ok" if ok else "FAIL", "" if ok else "  got %r" % got))
        n_fail += not ok
    print("gpu_cmd_diff self-test: %s" % ("FAILED (%d)" % n_fail if n_fail else "ok"))
    return 1 if n_fail else 0


def copy_shader(s):
    return None if s is None else {"code": list(s["code"]), "opdescs": list(s["opdescs"]), "entry": s.get("entry", 0)}


def probe_dir(path):
    """Checks every list the gpuprobe saved (sdmc:/3ds/ctrdk/gpuprobe/<case>.bin): one line per case."""
    import os
    rc = 0
    src = os.path.join(path, "ctl_recover.bin")  # the probe's first list: it carries the shader upload
    base = collect_shader(decode(load(src))) if os.path.exists(src) else None
    for name in sorted(os.listdir(path)):
        if not name.endswith(".bin"):
            continue
        fs = check(decode(load(os.path.join(path, name))), copy_shader(base))
        tagged = [m for _, m in fs if m.startswith("[")]
        other = [m for _, m in fs if not m.startswith("[")]
        first = (tagged or other or ["-"])[0]
        print("%-16s %2d tagged, %2d other  %s" % (name[:-4], len(tagged), len(other), first[:110]))
    return rc


def print_draws(draws):
    """One line per draw trigger (--draws)."""
    for d in draws:
        sp = " ".join("b%d@%08X s%d %s" % (b, st, sd, "%d vtx avail" % avail if avail is not None else "avail ?")
                      for b, st, sd, ex, need, end, avail in d["spans"])
        tx = " ".join("t%d %s %dx%d@%08X" % (t["unit"], t["fmt"], t["w"], t["h"], t["addr"]) for t in d["tex"])
        rng = "" if d["imax"] is None else " idx %d..%d" % (d["imin"], d["imax"])
        print("   draw %4d %s n=%d first=%d%s | %s | %s" % (d["n"], "E" if d["elements"] else "A", d["nv"], d["first"], rng, sp, tx))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("a", nargs="?")
    ap.add_argument("b", nargs="?")
    ap.add_argument("--self-test", action="store_true", help="test the rules on built lists")
    ap.add_argument("--probe-dir", help="check every list saved by the gpuprobe in this folder")
    ap.add_argument("--mem", help="the <stem>.mem memory dump (default: beside the list)")
    ap.add_argument("--txt", help="the <stem>.txt of the list (default: beside the list)")
    ap.add_argument("--draws", action="store_true", help="print one line per draw trigger")
    ap.add_argument("--shader", help="a list that uploads the vertex shader (citro3d uploads it once, so a hang dump "
                                     "has no code); the shader output rule reads the code from it")
    ap.add_argument("--shbin", help="a picasso .shbin vertex shader (the built gx.shbin): the shader rules read its code")
    ap.add_argument("-n", type=int, default=20, help="differences to print")
    ap.add_argument("--full", action="store_true")
    ap.add_argument("--addr", action="store_true", help="compare address registers too")
    args = ap.parse_args()
    if args.self_test:
        return self_test()
    if args.probe_dir:
        return probe_dir(args.probe_dir)
    if not args.a:
        ap.error("a dump file, --self-test or --probe-dir is needed")
    rc = 0
    shader_src = collect_shader(decode(load(args.shader))) if args.shader else load_shbin(args.shbin) if args.shbin else None
    lists = []
    for path in [p for p in (args.a, args.b) if p]:
        words = load(path)
        cmds = decode(words)
        lists.append((path, cmds))
        print("== %s: %d words, %s" % (path, len(words), summary(cmds)))
        stem = path[:-4] if path.endswith(".bin") else path
        mem_path = args.mem if args.mem and len(lists) == 1 else stem + ".mem"
        txt_path = args.txt if args.txt and len(lists) == 1 else stem + ".txt"
        mem = None
        if os.path.exists(mem_path):
            mem = Mem(mem_path, txt_path if os.path.exists(txt_path) else None)
            print("   memory dump %s: %d regions, %d bytes" % (mem_path, len(mem.regions), sum(r[2] for r in mem.regions)))
        else:
            print("   no memory dump (%s): index/attribute/texture data checks are skipped" % mem_path)
        pieces = piece_map(txt_path)
        if pieces:
            print("   %d command lists, %d pieces (%s)" % (len({p[1] for p in pieces}), len(pieces), txt_path))
        draws = []
        fs = check(cmds, copy_shader(shader_src), mem=mem, draws=draws)
        if os.path.exists(txt_path):
            fs.extend(fill_checks(cmds, txt_path))
        if args.draws:
            print_draws(draws)
        if fs:
            rc = 1
            print("   %d suspicious writes:" % len(fs))
            for pos, msg in fs[:40]:
                print("   @%d: %s%s" % (pos, msg, where(pieces, pos)))
            if len(fs) > 40:
                print("   ... %d more" % (len(fs) - 40))
        else:
            print("   no invalid writes found")
        if args.full:
            for c in cmds:
                print("   " + fmt_cmd(c))
    if len(lists) == 2:
        (pa, ca), (pb, cb) = lists
        ka = [key(c, args.addr) for c in ca]
        kb = [key(c, args.addr) for c in cb]
        sm = difflib.SequenceMatcher(None, ka, kb, autojunk=False)
        shown = 0
        same = True
        for tag, i1, i2, j1, j2 in sm.get_opcodes():
            if tag == "equal":
                continue
            same = False
            print("-- %s: A[%d:%d] B[%d:%d]" % (tag, i1, i2, j1, j2))
            for c in ca[i1:i2][:6]:
                print("   A " + fmt_cmd(c))
            for c in cb[j1:j2][:6]:
                print("   B " + fmt_cmd(c))
            shown += 1
            if shown >= args.n:
                print("... more differences not shown (-n)")
                break
        if same:
            print("== the two lists are identical%s" % ("" if args.addr else " (address register values masked)"))
    return rc


if __name__ == "__main__":
    sys.exit(main())
