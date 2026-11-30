# Work queue to the finish line

Updated 2026-11-22. Owner goals: original GameCube frame rates, stereo 3D, all three regions in the first release, an options menu, Dolphin save import, a user README. Agents take items from the top of each lane.

**Limits:**
- at most 3 Azahar instances at once (`run_azahar.py` slot lock), so Azahar-heavy items queue behind each other;
- hardware items wait until `ctr-devkit` is in.

## Running now

| Item | Agent |
|---|---|
| Galleries, effect and battle sweeps, `gon_02` GameCube comparison (lane A 5, B 3-4) | Opus |
| Systems tests: saves, copy/delete, game over, reset, pause tabs, mail, journal (lane B 6) | Opus |
| Story checkpoints, every chapter, port vs Dolphin (lane B 2) | Opus |
| Shader path: matrix palette, lighting, `MTX3x4` texgen, bbox from positions; then pipelined frame end and delta recording (lane C 3, 5) | Opus |
| Console walk: queued padfiles/test runs on the console (`hw_walk.py`, ctr-devkit files/queue) | Sonnet |
| Missing-pose writes in `animPoseMain` (bad low-memory writes) | Sonnet |
| TEV fixes for bomb, flame_n64, itemget, stageclear, explosion_n64 | Opus |
| 60 fps sanity audit (`PORT_3DS_60FPS.md` step 1) | Opus |
| NDSP stream clicks in `gor_01` | Sonnet |
| Load times: breakdown vs Dolphin, batched disc reads, ARAM wait | Sonnet |

**Done since the last update:** stereo 3D (Azahar), GX translation thread (`gxthread`), recorded inputs, Japanese ROM font, versioning and release script, battle-stage sweep hook, PM64-style bottom screen, SD access confined to core 1 (`sdstats`), large GX tables moved to the heap (image end 0x00ADED28; build fails past 0x01000000), emulator and build throttling.

## Lane A: tooling (Azahar)

1. `hw_harness.py` on top of `devupdate`, with Azahar and hardware targets: test lists, results JSON. *Needs `ctr-devkit`.*
2. **Deterministic test mode:** game time advances exactly 1/60 s per frame (1/50 for PAL), so the same inputs replay the same way.
3. **Recorded inputs: done.** `padrec=`/`padfile=`, `dtm2pad.py`; a recorded title-to-new-save run replays identically in the port and the GameCube debug DOL (340/340 `gwdump` records) once card timing follows Dolphin under `determ` and both cards start empty.
4. **GameCube debug DOL:** the same source with the same test switches, non-matching and separate from the matching build, so `fx=`, `battle=` and story jumps behave alike in Dolphin and the port.
5. **Galleries:** `fx=<effect>` and `battle=<id>`, screenshotted in both builds and diffed automatically.
6. **GX feature census:** runtime hashes of TEV, blend, texture-format and indirect configurations, compared with a static scan of `src/`.
7. **Per-frame `GlobalWork` comparison against Dolphin** (story flags, sequence, positions), stopping at the first divergence.

## Lane B: correctness (Azahar, after the A items they need)

1. ~~Storybook `stg` maps~~: these are the 52 battle-background maps. **Done:** swept through a battle, 52/52 ok. The `hei_01` host now comes from a registered sweep-entry hook (`plat_sweep_register_entry_hook`, `port3ds/include/plat/sweep.h`), so the generic sweep code holds no TTYD map names (portability).
2. Story playthrough, chapter by chapter, including the Peach and Bowser interludes and Bowser's side-scrolling stages, through the ending and credits. **Checkpoints done (2026-11-23):** `storyjump=` (the game's own story table, both builds) and `tools/port3ds/story_sweep.py`, 76 points ([PORT_3DS_TESTING.md](PORT_3DS_TESTING.md), "Story sweep").
   - **Results:** no port crash or hang. State equal for the whole run in 40 points. 22 diverge first in `rng` only (most likely the sound timing of F 5), 4 by one float ULP, and 1 in a `gsw` hash (Glitzville card).
   - **Open, port-side visual bugs:**
     - map fog missing or much weaker (`tik`, `gon_11`, `las`; not the vertex-shader path);
     - dark "CHAPTER" letters on every chapter card;
     - the Glitz Pit big screen (EFB copy) black;
     - the Glitz Pit audience sprites smaller;
     - the Pirate's Grotto water opaque.
   - **Open, divergence:** in 8 points Mario does not jump at an A press (frame 700) where the GameCube does.
   - **Still to do:** a full input replay (a TAS or recorded play) once one exists.
3. Battles: every action command, partner and special move, boss, hazard and audience event, through `battle=` plus a test hook that picks moves and forces action-command results.
4. Effects: all of `src/effect/` and `src/effect/n64/`, plus the screen-copy, indirect-texture and z-texture scenes, with per-game GX overrides where the PICA can't. This includes the curtain fix and closing out the prologue-cabin black frames.
5. Side content: the Pit of 100 Trials, Trouble Center, Pianta Parlor, quizzes, cooking, shops, the transformations. **Done in Azahar (2026-11-24):** `tools/port3ds/side_test.py`, 11 scenarios (PORT_3DS_TESTING.md, "Side content tests"). Fixed on the way: `winMgrSelectEntry` took a pointer item list for a list type on the port (Zess T.'s cooking list read past `select_desc_tbl`). Open: the Tube Game's quit back to `gor_03` dies with "GX: no memory for a 164x210 copy texture" (GX owner); the Bunny Teresa table in `gor_03` was not reached by placement, so the minigames are entered by warping to their maps; the Pit runs floors 1 and 2 only.
6. Systems: save/load in every slot, copy and delete, game over, soft reset, every pause-menu tab, mail, journal. **Done in Azahar (2026-11-22):** `tools/port3ds/systems_test.py`, 9 scenarios, 9 pass (PORT_3DS_TESTING.md, "Systems tests"). Open: Mario stands 5 units from the saved position after a load (Dolphin comparison pending); the same scenarios on hardware.
7. Regions: JP and PAL through the converter. PAL at 50 and 60 Hz, all languages. Each passes boot, a new game, and the map sweep.

## Lane C: performance (to the original frame rates)

1. GX display-list cache (running).
2. The cheap state fixes:
   - a state version separate from matrix loads;
   - fog table caching;
   - an unlit fast path;
   - draw merging on the render thread.
3. Vertex shader transform, gated by the no-z-fighting, no-seams tests (`PORT_3DS_GPU_OFFLOAD.md`). Then immediate mode, the matrix palette, and lighting.
4. Game arena in linear memory (Star3D's idea), so the GPU reads game data without copies.
5. GX translation off the game thread: **built** (`gxthread=0/1/2/3`, verify mode, late-read audit, array snapshots). Output identical in all modes; in Azahar mode 2 is faster only in `aaa_00` (50.2 to 45.4 ms), equal in `gor_01`, about 1 ms slower in battle, so the default stays 0. Next: hardware numbers (`gxthreadstats`), and cheaper recording (state deltas at draws, Star3D-style).
6. Per-voice NDSP audio: **done behind `ndspvoices=1`**, with loops re-aligned at load. It cuts audio CPU by 16–30%. Streams on NDSP channels **done behind `ndspstreams=1`** (fill time down about 43% with voices). Open: extra clicks in `gor_01` with streams, the 1.6 dB level gap against paper-cut (in what plays, not the mixer), ADPCM history across wave buffers on firmware. Hardware check before either becomes the default.
7. **Stereo 3D: done in Azahar** by depth reprojection (`stereo3d` option, `stereoforce=`). Slider 0 is pixel-identical to mono; +11% render-thread time, +0.4 ms GPU, about 350 KB more VRAM. Open: hardware judgement (checklist 14); 2D draws that write depth see the first eye's depth.
8. QTM placement and the core-1 limit, decided by hardware numbers (Lane D).
9. Frame pacing: no VBlank wait after a long frame; PAL at 50 Hz.

## Lane D: hardware (after `ctr-devkit`)

1. The `ctr-devkit` hardware checklist:
   - a running title installing its own CIA, then relaunching;
   - deliver arguments surviving the relaunch;
   - `am:net` under Luma's homebrew loader;
   - SVC 0x3B;
   - `crashtest=segv`.
2. Probe as a CIA: QTM vs heap vs linear bandwidth from each core, and GPU reads from QTM.
3. Rosalina profiles of Mario's house, Rogueport and a battle. A `cpulimit` 0/30/80 comparison.
4. Sleep and HOME: the GPU hold fix and the early CPU-limit drop. Live log from the CIA.
5. The hardware-only warning `gpu: copy target 2 cannot be rendered to`.
6. Multi-hour stability: memory, log volume, saves.

## Lane F: found along the way

1. **THP movie decoder in C: done (2026-11-22, from aurora, MIT).** Untested in game: the US disc has no movie. Check the timing on hardware. The JP and PAL `dig` map's `demo.thp` plays black and silent today, because the SDK's THP decoder is PowerPC assembly and the port stubs it. The plan forbids stubs. Write a C Motion-JPEG plus THP audio decoder (portable, in the library layer).
2. **JP ROM font (SJIS).** Done (2026-11-30): `port3ds/game/os_font.c` draws the IPL's SJIS glyph set (24x24 cells, nine 512x512 sheets, the SDK's glyph order from `tools/port3ds/gen_sjis_map.py`) at `OSLoadFont`/`OSInitFont` from the console's system font (`port3ds/plat/sysfont.c`); no font file is built or shipped, and the JP build configures without Pillow. Pending, console: `fonttest=sjis` on the New 3DS (glyphs upright, not mirrored, readable; the sheet decode follows libctru's and Azahar's texture conventions and is not yet seen on hardware), the time `OSLoadFont` takes, and a check in the JP game (boot, the progressive-scan prompt, text widths).
3. **JP and PAL discs from the owner,** to run plan section 9.1's steps.
4. **Battle "struck first" black band (gon_02):**
   - Traced to the map object `kuro1`, a black frame around the room. It is identical on disc and in the port, drawn every frame, and nothing hides it. Its bottom bar shows below the floor at the camera position of that moment.
   - Likely the original game's behaviour, but confirm against a GameCube frame through the gallery tool (Dolphin screenshot of `gon_02` with `story=30`, frames 592-616), and compare the camera with `gw_diff`.
5. **`hei_01` battle-start divergence against Dolphin:**
   - **Cause:** two ambient sound effects end later in the port (frames 802/850) than in Dolphin (767/769). Dolphin's DSP fast-forwards silent voices (volume 0) about 46× through their remaining samples, while our mixer steps them at the normal rate.
   - **Effect:** the RNG use differs from there.
   - **Status:** accepted as a known difference until real GameCube behaviour is known. `gw_diff` comparisons stop at the first `psndENVMain` restart.
   - **To resolve:** a real-hardware DSP reference for silent voices, then match it in `hw_pcmixer.c`'s null and full mix paths.
6. **Copy targets that fail on VRAM: fixed 2026-11-22** (follow the GX copy format, plus a strip fallback through a scratch target; hardware check pending). the pause menu's 1024×512 RGBA8 capture doesn't fit the free VRAM, and citro3d can't render to linear textures, so the copy was skipped. Fix in progress: follow the game's copy format, plus a tiled VRAM-scratch fallback into linear memory.
7. **The DVD manager's idle loop** polls instead of blocking (`os_thread.c`'s `OSYieldThread`). Measure on hardware behind a switch.

## Lane E: leftovers and release

1. **Phase 5:** audio golden-hash comparison against paper-cut.
2. **Phase PRs:** `port3ds` into `main` at the phase boundaries. *Pushing needs the owner's OK each time.*
3. **Options menu** (controls, quality, 3D), separate from the debug Select menu.
4. **Dolphin `.gci` save import** into the port's SD save files.
5. **User README/guide:** dumping your own disc, installing, controls.
6. **Versioning and release process.** After release: the `libgc3ds` and `ctr-devkit` repository splits.
