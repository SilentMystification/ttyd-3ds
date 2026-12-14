# Resolution modes (Options "Resolution")

Branch `resmodes`, 2026-12-01. Replaces the A/B switch `efbnative`.

## The five modes

| Value | Name | EFB rendered | Shape on the 400x240 top screen | Use |
|---|---|---|---|---|
| 0 | GC Native (default) | 608x480 (the game's own) | 4:3, 304x240, black bars | the reference: picture-identity tests run here |
| 1 | GC Wide | 800x480 | fills the screen (5:3), Hor+ | wide picture, 2x supersampled |
| 2 | 3DS Native | 304x240 | 4:3, black bars, one EFB pixel per screen pixel | performance |
| 3 | 3DS Wide | 400x240 | fills the screen, Hor+ | performance, wide |
| 4 | Performance | 400x304 (0.6575 on x, 0.633 on y) | 4:3, 304x240, black bars, framing as GC Native | the 60 fps mode (stage 11 `efbscale`, branch `efb400`) |

Where: Options, the platform's **Settings** tab (the general tab: Reboot Game, Debug mode, language and import live
there) and again on the game's **Display** tab (same key). Stored as `resmode` in `sdmc:/3ds/ttyd/options.txt`.

**Applies at the end of the next frame** (2026-12-03), except GC Wide from another boot mode and
the other way, and entering Performance from another mode (not pixel-identical to a boot in it yet), which apply after Reboot Game. `plat_gpu_init` reads the mode at boot and lays the EFB zones of the VRAM
table for it (GC Native's rows, or GC Wide's when it booted in GC Wide). A change of the option calls
`plat_gpu_resmode_request`; `plat_gpu_frame_end` applies it between two frames: GPU sync, the mode's sizes, the table
built again (the EFB rows move inside their zones; the rest of a zone is a texture arena), the tier's changed arenas
given back (textures to their linear copies, epoch bump, sync), the EFB target bound again in place and cleared, stereo's
resources freed, the viewport and scissor blocks of `gxone` reset. See docs/archive/PORT_3DS_QTM.md, "Resolution mode and the
VRAM table". The Reboot Game row shows `needed` and the Settings status line says "Resolution applies after Reboot Game"
only while the option differs from the mode in force and the change cannot apply at run time.

**GC Wide size: 800x480, not 854x480.** The top screen is 400x240, 5:3 (not 16:9). 800x480 is exactly twice it, so
the present stays the existing 2:1 downscale of the 800-row region, and the region already exists in the 512x1024 EFB
target (the GC picture sits at rows 96..703 of it). 854 would need a non-integer squeeze or a crop. VRAM with efbpack
(D24): colour 512x800x4 = 1600 KB (GC Native 1248 KB), depth 1200 KB (936 KB): +616 KB. Boot log in Azahar with
GC Wide: "VRAM after the EFB, the screen and a 256 KB copy scratch: 1510 KB free, largest block 1024 KB" (efbpack=0
default layout). With `vramtable=1` the table is built at boot from the window of the mode in force
(`efb_pack_create` allocates the rows the mode shows; the table takes what it allocated): GC Wide + vramtable +
stereo boots and runs a battle in Azahar ("vramSpaceFree after the table: 129 KB").

Switch `resmode=0..3` wins over the option (debug3ds.txt). **Every test tool pins `resmode=0`** unless the run names a
mode: `run_azahar.py` (so `determ_ab.py`, `gx_perf_ab.py`, `region_smoke.py`, `gw_diff.py`, galleries), `run_hw.py`,
`hw_baseline.py` (`run_switches`; configs `R0`..`R3`, `BR0`..`BR3` name a mode), `console_session/session.py`
(`entry_for`). A saved option in a profile or on the console never changes a test.

**How the modes are judged.** GC Native must be byte-identical to the base (determ shots). 3DS Native and 3DS Wide
are the performance modes, GC Wide the picture mode; all three are compared with GC Native by game state (`determ
gwdump`) and by GPU ms on the console (`console_session/resmodes.json`, owner-gated, not run).

## How the wide view is made (Hor+)

Aurora (the PC port layer) widens by letting the game set a wider projection and stretching the logical viewport to
the wider framebuffer (`lib/gx/gx.cpp` `map_logical_viewport`, `VILockAspectRatio`); the game side decides what is
wide. Here the game's code and memory must stay the GC's, so the widening is in the GX layer, at draw time only:

- `gx_state.c gx_wide_update`: the game's projection and viewport are kept as set (`gx.proj_g`, `gx.vp_g`: the
  getters `GXGetProjectionv`/`GXGetViewportv`, the shadow state and the verify read these). A **perspective**
  projection drawn through a **full-width** viewport (left 0, width 608) is widened: the viewport becomes
  -96..704 and the projection's x row (`p[1]`, `p[2]`) is scaled by 608/800. A point keeps its window position, so
  the centre 608 columns are exactly the GC picture; the vertical field of view is unchanged; more world shows at
  the sides. No zoom, no crop, no stretch.
- `gx_draw.c build_sci`: while a draw is widened, a full-width scissor (0..608) opens to the viewport (-96..704).
- `gx_draw.c xf_position`: window positions (the bounding box `GXReadBoundingBox`, line widths, area tests) come
  from the game's projection and viewport, so the bounding box the game reads is the GC's.
- `gpu.c draw_rect_quad`: a full-width clear also clears the added columns; the present shows the whole region; the
  stereo depth grid covers EFB x -96..704.
- Orthographic draws and viewports smaller than the EFB (renders to textures, EFB copies) are not changed: **EFB
  copies used as game textures keep the size and content the game asks for** (the centre 608 columns are the GC
  picture, so a copy of the screen holds the GC image).

## Culling sites (owner rule 2: draw-only tests use the wide frustum, logic tests keep the GC result)

| Site | What it decides | Kind | Frustum now |
|---|---|---|---|
| `mapdrv.c` `MAP_CLIP_IN` (mapDisp and the port's parallel pass `portMapDispObj`): map object bbox corners against the projection | whether a map object is queued for drawing (dispEntry) | draw only | **wide**: x in [-800/608, 800/608] (`mapWideClipX`, TARGET_PORT) |
| `mobjdrv.c` mobj loop: origin projected, `|x| > 1.5` skips | the mobj's dispEntry calls only (pose update runs before) | draw only | **wide**: `|x| > 1.5 * 800/608` (TARGET_PORT) |
| `npcdrv.c:1172` NPC origin projected, `|x| <= 2` | dispEntry, but also `animPoseVivianMain`, material flags, shadow entries | mixed (pose state) | **GC test kept** (identity). Its margin (2.0) already covers the wide picture edge (1.316), so no NPC origin inside the wide view is culled |
| `mario.c marioChkInScreen` (0..600 x 0..535 in game pixels; callers mario_motion, party, mot_damage, evt_party, party_nokonoko) | Mario/partner placement, forced moves | logic | GC (reads the game's own projection/viewport through the getters) |
| `evt_msg.c:129` speaker `|scr.x| >= 300` | which side the balloon tail points | logic (window state) | GC |
| `GXReadBoundingBox` users (npcdrv 475/503, win_log, sac_scissor, seq_e3) | sizes and placements the game computes | logic | GC (bounding box from the game's projection, clamped to the game's scissor) |
| `dispCalcZ`, `btlGetScreenPoint`, battle audience star, `getScreenPoint` users (eff_fire bounds) | depth order and 2D positions in the 608x480 2D space | not culling | unchanged (the 2D space keeps its GC coordinates) |

Pop-in that remains: anything the game removes or hides by its own logic outside the 4:3 view (none found besides
the NPC test above, whose margin covers the wide view). Map geometry that ends just outside the 4:3 view (built
for 4:3 only) shows its edge in the side columns: seen in the prologue's ocean title scene (`aaa_00`, the sky plane
ends in the top corners).

## UI and full-screen elements (owner rule 3)

TTYD's 2D camera ("2d", `camInit`) is a perspective camera; HUD, menus and windows are drawn through it with a
full-width viewport, so the GX widening applies to them as to 3D: they keep their GC places and size.

| Element class | Handling | Where |
|---|---|---|
| HUD counters (HP, FP, star power, coins) | unchanged: centred 4:3 layout, not stretched, not anchored to the edges. Anchoring would need the draw positions moved per element (game state holds them); not done | - |
| Menus (pause menu, battle menus), text windows, message balloons | unchanged: centred 4:3, correct aspect. The pause menu's captured background covers the centre; the side columns show the live map behind it | - |
| Elements the game parks outside 4:3 (slide-in windows) | now visible in the side columns while they slide | inherent to Hor+ |
| Colour fades, iris and spot fades (`disp_texture`), fade-camera black cover (`disp_dummy_black`) | full width: the quad and its texture coordinates are widened by 800/608 (iris and spot keep their shape) | fadedrv.c, TARGET_PORT |
| Curtains and page-flip / stage animations (`disp_maku`) and their depth fill (`zFill`) | full width: the animation is widened about the screen centre (a decorative cover; the curtain is stretched by 800/608), the depth fill covers the wide view | fadedrv.c, TARGET_PORT |
| EFB copies used as textures (pause background, screen effects, battle transitions) | the size and content the game asks for (the GC picture) | gpu.c, unchanged |
| Prologue storybook frame (`aaa_00`) | not widened: a 4:3 frame; the scene shows above and below its bars in the side columns | open |

## Checks (Azahar, dev build)

- **GC Native picture:** `determ_ab.py --build base(254ef6a1) --build-b resmodes --a "" --b "resmode=0"`, gor_01,
  pik_00, battle, pause, frames 780-785: every compared shot byte-identical (23 of 23; the base missed one pause
  shot). Repeated on the final build for gor_01 and battle (see the commit).
- **Game state:** each mode against GC Native, one build, `determ gwdump=10`, `gw_diff.py --logs`: gor_01 with a
  walking padscript (92 records, f 10..920), pik_00 with `stereoforce=1` (82), battle `gon_02 battle=1
  btlauto=perfect` (142, to f 1420), pause menu (82), the prologue (442, to f 4420): all records equal in GC Wide,
  3DS Native and 3DS Wide (32 fields each).
- **Screenshots** (`shotat` + `scrshot`: the 400x240 screen, and both eyes with stereo) of all four modes in the five
  scenes, looked at: wide modes fill the screen with more world at the sides; HUD, pause menu and battle UI at their
  GC places, not stretched; curtains and fades cover the full width (after the `disp_maku` fix); stereo eyes fine;
  4:3 modes pillarboxed as before. Known: the prologue storybook frame and the title-ocean set are 4:3 only.
- No crash, no fatal line in any run.
