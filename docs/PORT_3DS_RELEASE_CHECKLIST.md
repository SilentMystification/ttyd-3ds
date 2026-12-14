# 3DS port: release goals checklist

Audit of 2026-11-30 (branch `relgoals`, from `port3ds` at `cc2aab3f`). One row per owner release goal (PORT_3DS_BACKLOG.md,
first paragraph): status, evidence, what blocks it. The release steps themselves are in [RELEASE.md](RELEASE.md).

Status words: **done** (in the code and checked), **done, console unverified** (in the code, checked on the host or in
Azahar only), **open** (work remains), **blocked** (needs the owner or the console).

## Summary

| # | Goal | Status | Blocker |
| --- | --- | --- | --- |
| 1 | Original GameCube frame rate (60 fps NTSC, field and battle) | open | performance work; console frame times |
| 2 | Stereo 3D | done, console unverified | console tuning and cost (owner-gated) |
| 3 | US, JP and PAL released at once | open (builds done) | JP and PAL in-game testing; JP font on the console |
| 4 | Options menu | done | none |
| 5 | Import of `.gci` saves | done, console unverified | a real Dolphin / GameCube save on the console |
| 6 | README for players | done | none |
| 7 | Standing rule: no game assets in the CIA / 3dsx | done | none |

## 1. Original frame rate: 60 fps

- **Status: open.** The definition of done is in [PORT_3DS_60FPS.md](archive/PORT_3DS_60FPS.md), "Done when": the fps HUD at 60
  in every scene of the map sweep, the story checkpoints and the battle gallery, on the console, stereo off.
- **Evidence:** PORT_3DS_60FPS.md, "Where the remaining ms are" (Azahar, best configuration): game thread 25.4 ms
  (`gor_01`), 33.7 ms (`pik_00`), 24.4 ms (`usu_00`), 22.5 ms (battle) against the 16.7 ms budget; translator thread
  24.5 / 29.4 / 17.2 ms. Azahar milliseconds are ratios, not console times.
- **Blockers:**
  - the performance work (PORT_3DS_GX_PERF.md, PORT_3DS_MULTICORE.md, the switches in PORT_3DS_SWITCHES.md marked
    PENDING-CONSOLE);
  - console frame times: `tools/port3ds/hw_baseline.py` (PORT_3DS_60FPS.md "Step 2") needs an owner-gated console
    session. No console frame-time table is recorded in the docs.
- **PAL:** the 50/60 Hz prompt is answered per session (`os_region.c`; switch `hz=50`), the 3DS screen runs at 60 Hz.

## 2. Stereo 3D

- **Status: done, console unverified.**
- **Evidence:** `port3ds/plat/stereo.c` (one render, the second eye reprojected from the depth buffer; the 3D slider
  and Options > Display > 3D effect); PORT_3DS_SWITCHES.md lists stereo identity tests in Azahar (18/18 with
  `gxonehop`).
- **Blockers:** `stereosep`, `stereoconv`, `stereogrid` are PENDING-CONSOLE (PORT_3DS_SWITCHES.md: "constant after a
  console 3D view"); the stereo cost on the console is not measured (60 fps "Done when" asks for it). Owner-gated.

## 3. All three regions at once

- **Status: open; the builds are done.**
- **Evidence (2026-11-30):**
  - `tools/port3ds/build.sh --dev --no-cia . -DREGION=JP` and `-DREGION=PAL` configure and compile; the build no longer
    runs Pillow or downloads a font; `build.sh` (US, release, CIA) compiles; `check_image_arrays: no image arrays compiled in` in each.
  - The JP build's ROM font is drawn from the 3DS system font at run time (`port3ds/plat/sysfont.c`,
    `port3ds/game/os_font.c`); the build generates only the cell layout (`tools/port3ds/gen_sjis_map.py`, standard
    library). The Noto-based `res/sjis_font.bin`, its generator `gen_sjis_font.py` and `plat/res.c` are removed, so the
    release package has no `res/` folder and the JP build no longer needs a file on the SD card.
  - `ARENA_HI` (tools/port3ds/gen_disc_data.py:58-62) has all three values; `--print-arena` on `iso/G8MJ01.iso` and
    `iso/G8MP01.iso` gives the committed `0x817EE740` and `0x817E8020`. `release.py` packages all three regions.
  - PAL: Options > Settings > Game language now applies (`port3ds/game/os_region.c` OSGetLanguage: switch `lang=`,
    else the option 1..5, else the 3DS system language); before it was stored only.
  - Region-specific code paths in the port: `card.c` own_ids / foreign_region (game codes), `os_font.c`
    OSGetFontEncode (SJIS for JP), `os_region.c` (PAL language, EURGB60), `options_ttyd.c` (PAL language row),
    `CMakeLists.txt:12-50` (region to version, CIA IDs), `sources_G8MJ01.cmake`, `sources_G8MP01.cmake`.
- **Missing, per region:**
  - **JP (G8MJ01):** in-game testing (boot, title, new game, map sweep: PORT_3DS_BACKLOG.md lane B item 7); the ROM
    font on the console (`fonttest=sjis`: glyphs upright, readable; the sheet decode in `sysfont.c` follows libctru's
    `fontCalcGlyphPos` and Azahar's texture layout and is not yet seen on hardware; the time `OSLoadFont` takes);
    half-width katakana (U+FF61..FF9F) cells stay empty if the 3DS font lacks them; the `dig` map's THP movie
    (PORT_3DS_BACKLOG.md, Lane E item 1, now a C decoder: untested in game).
  - **PAL (G8MP01):** in-game testing in all five languages and at 50 Hz (lane B item 7); the `dig` THP movie as JP.
  - **US (G8ME01):** none specific to the region.
  - The discs are in the main checkout's `iso/` (`G8MJ01.iso`, `G8MP01.iso`), so JP and PAL Azahar runs can start
    without the owner; the console runs are owner-gated.

## 4. Options menu

- **Status: done.** Six tabs (Settings, Ctrl, Display, Sound, Perf, Debug while Debug mode is on);
  `port3ds/plat/options_menu.c`, `port3ds/plat/menu.c`, `port3ds/game/options_ttyd.c`; docs/USER_GUIDE.md "Options
  menu".
- **Added 2026-11-30:** a generic action row (`PLAT_OPT_ACTION`: first A shows what it will do, second A runs it;
  `include/plat/options.h`), help text for game rows, and `plat_options_reboot_game`. Used by "Import .gci save".

## 5. Import of `.gci` saves

- **Status: done, console unverified.**
- **Flow:** the player copies a `.gci` (Dolphin: Memory Card Manager > Export GCI) into `sdmc:/3ds/ttyd/`. At the next
  start, or after Options > Settings > Import .gci save (A twice: the game restarts), `port_card_import`
  (`port3ds/game/card.c`) runs in `CARDInit` before the game mounts the card: it checks each file (own release's game
  code and maker 01, block count against the size, `port_card_import_check` in `save_swap.c`: the file name inside,
  the header block's checksum, at least one slot passing), imports the newest, backs up the replaced save to
  `backup/<name>-<YYYYMMDD-HHMMSS>.gci` (nothing changes if that fails), writes the new file through
  `card/import.tmp`, renames the source `.gci.imported` (others `.gci.skipped`), and shows one line on the bottom
  screen for two minutes (`plat_notice`, `plat/menu.c`, in any Debug mode). Rules and messages: docs/USER_GUIDE.md,
  "Importing a save (.gci)"; port3ds/README.md "Saves".
- **Evidence:**
  - `tools/port3ds/test_gci.py selftest`: 122 passed, 0 failed (US, JP, PAL builds of card.c and save_swap.c on the
    host). 16 checks per release are new: dry run changes nothing; import replaces the save byte for byte; backup is
    byte for byte; source renamed; a second start imports nothing; no earlier save; an earlier save under another
    name in `card/`; refusals (other region, damaged header, cut short, other file name, 2-byte file) with message
    and no change; two exports (newer wins, older `.skipped`); an earlier port (little-endian) save. All saves are
    synthetic (`make_save_data`).
  - Azahar, one run (US release CIA, synthetic `Paper Mario.gci` and a JP `.gci` in the profile's `sdmc:/3ds/ttyd/`):
    log `card: import: Paper Mario.gci -> card/01-G8ME-mariost_save_file.gci (4 of 4 slots usable)`, the JP file
    refused and left, `backup/01-G8ME-mariost_save_file-20261130-174959.gci` written, the source renamed
    `.gci.imported`, and the notice on the bottom screen (screenshot `shotbottom=300`). The notice text was shortened
    afterwards to fit 40 columns (host-tested, not re-run in Azahar).
- **Blockers:** a real Dolphin or GameCube save loaded in the game (none in the repository, by rule); the import on
  the console's SD card (FAT rename and time stamp).
- **Not supported:** `.gcs` / `.sav` (convert in Dolphin first); raw memory card images (`.raw`, `.gcp`).

## 6. README for players

- **Status: done.** `port3ds/README.md` (what it is, requirements, install, options tabs, saves and import, stereo 3D,
  known issues, building, the game-asset rule); a link from the root README. `release.py` packages it as `README.md`
  next to `USER_GUIDE.md`.

## 7. No game assets in the CIA / 3dsx

- **Status: done.** `check_image_arrays.py` after every link (allowed list empty); `release.py` refuses an artifact
  that looks like a disc image or is over 64 MB; docs/RELEASE.md "Standing rule". No font ships any more (goal 3).

## Release steps not yet run

From docs/RELEASE.md "Checklist": the full map sweep for the milestone, the galleries and sweeps, the acceptance tests,
the wrong-disc check for JP and PAL, PORT_3DS_HW_CHECKLIST.md on the New 3DS, the version bump, CHANGELOG.md, the tag
(owner), `release.py`, the artifact check, publishing (owner).

## Open owner questions

1. JP and PAL in-game testing: run it now in Azahar from the discs in `iso/` (map sweep per region is a milestone
   sweep), or after the 60 fps work?
2. Console session for this branch: `fonttest=sjis` on the JP build (system-font glyphs), the import with a real
   Dolphin save, stereo tuning. Go for these in one session?
3. Is a release acceptable below 60 fps (with the frame rate listed under known issues), or is 60 fps a hard gate
   for the first release?
4. Do you have a real Dolphin or GameCube TTYD save (any region) for a console test of the import? It stays out of
   the repository.
