# Paper Mario: The Thousand-Year Door for New 3DS

A port of the GameCube game to the New Nintendo 3DS family. It runs the decompiled game code of this repository
natively on the 3DS and reads all game data from **your own** GameCube disc image at run time.

This file is for players. The full guide (every message, every option, troubleshooting) is
[docs/USER_GUIDE.md](../docs/USER_GUIDE.md) (`USER_GUIDE.md` in a release package). Developers read
[docs/PORT_3DS_TESTING.md](../docs/PORT_3DS_TESTING.md).

## No game data in the port

- The CIA and the 3dsx contain only program code and placeholder icon, banner and sound. They contain **no** models,
  textures, maps, music, text or fonts of the game.
- Everything the game needs comes from the disc image you dumped from your own disc. The port does not help you get
  one.
- The Japanese build draws the GameCube system font from the 3DS's own system font. No font file ships with the port.
- This is a fan project. It is not affiliated with or endorsed by Nintendo or Intelligent Systems.

## Requirements

- A **New 3DS, New 3DS XL or New 2DS XL**. An Old 3DS or 2DS cannot run it (the port shows a message and stops).
- **Luma3DS** custom firmware, and **FBI** (or another CIA installer).
- **The DSP firmware dump** at `sdmc:/3ds/dspfirm.cdc` (make it once with the DSP1 homebrew). Without it the game runs
  with no sound.
- **A disc image of the game**, dumped from your own disc:
  - a plain, full `.iso` (about 1.4 GB). RVZ, GCZ, CISO, WIA and NKit images are not read; convert them to `.iso`
    first (Dolphin: right-click the game, Convert);
  - revision 0 of one of the three releases. Each region has its own build, and a build starts only with its own disc:

    | Disc | Game ID | Files |
    | --- | --- | --- |
    | North America | G8ME01 | `ttyd-3ds-<version>-us.cia` / `.3dsx` |
    | Japan | G8MJ01 | `ttyd-3ds-<version>-jp.cia` / `.3dsx` |
    | Europe | G8MP01 | `ttyd-3ds-<version>-pal.cia` / `.3dsx` |

## Install

1. Check the download against `SHA256SUMS` (`sha256sum -c SHA256SUMS`).
2. Install the CIA of your disc's region with FBI. The CIA is the supported way: it sets the memory mode and the CPU
   speed the game needs. The `.3dsx` (Homebrew Launcher) can fail with "Not enough memory"; then use the CIA.
3. Copy your disc image to **`sdmc:/3ds/ttyd/`** (make the folder if it is not there). The name does not matter: any file name; the game reads the game ID and revision from the image header, not from the name. Plain `.iso`/`.gcm` (also `.nkit.iso`), `.ciso` and `.gcz` images work; `.rvz` and `.wia` are not supported yet (the log names them as unsupported). Images for the other regions can stay beside it: the game uses the one for the CIA's region. If two images fit, it uses the one named on the first line of `sdmc:/3ds/ttyd/disc.txt`, else the newest file. The log (`latest.log`) lists every image it looked at and why each was refused.
4. Start **TTYD 3DS** from the HOME Menu.

There is no conversion step. The port converts models, maps and textures from the disc while you play.

## Options menu

Press **SELECT**, or touch the status lines at the top of the bottom screen. The game pauses while the menu is open.
**L / R** change the tab, **Up / Down** select, **Left / Right** or **A** change, **B** or **SELECT** close.
Settings are saved in `sdmc:/3ds/ttyd/options.txt` (delete it to get the defaults back).

| Tab | What is on it |
| --- | --- |
| Settings | Reboot Game, Exit to Home Screen, Exit to Homebrew Menu, Debug mode, Game language (Europe build only), **Import .gci save** |
| Ctrl | Which 3DS button presses each GameCube button; C-stick nub or D-pad as the C-stick; reset to defaults |
| Display | 3D effect on/off, bottom screen HUD (off, FPS only, full), texture filter (game, linear, mip, nearest), quality |
| Sound | Master volume |
| Perf | Quality mode and the FPS HUD (the same settings as on Display) |
| Debug | Developer tools. Shown only while Debug mode is on (off in release builds by default) |

Default controls: A, B, X, Y, START, D-pad and the Circle Pad as on the GameCube controller; C-stick nub = C-stick;
L and R = L and R (fully pressed); ZR = Z. ZL does nothing until you give it a job on the Ctrl tab.

## Saves

- Saves are files in `sdmc:/3ds/ttyd/card/`, in the GameCube memory card file format (GCI) that Dolphin also uses.
  The save of the North American release is `01-G8ME-mariost_save_file.gci` (Japan: `G8MJ`, Europe: `G8MP`); all four
  save slots are in it.
- Back up by copying the `card` folder to a computer while the game is closed.

### Importing a save from Dolphin or a GameCube

1. Get a `.gci` file of the game's save:
   - Dolphin: Tools > Memory Card Manager, select the Paper Mario save, **Export GCI**. With a "GCI folder" memory
     card, the file is already in Dolphin's `GC/<region>/Card A/` folder.
   - A real GameCube memory card: copy the save off with a GameCube save tool that writes `.gci` files (for example
     GCMM). `.gcs` and `.sav` files are other formats; convert them to `.gci` in Dolphin's Memory Card Manager first.
2. Copy the `.gci` file into **`sdmc:/3ds/ttyd/`** (the folder of the disc image, not `card/`). Any file name that ends in
   `.gci` works; the port reads the save's real name from inside the file.
3. Start the game, or, while it runs, open Options > Settings > **Import .gci save** and press A twice (the game then
   restarts; a `.3dsx` returns to the Homebrew Launcher, start it again).
4. The bottom screen shows the result for two minutes, above the build number, for example
   `Imported Paper Mario.gci, backup made`.

What the import does:

- It takes the file only if it is a save of **the same release** as your build (a European save does not load in the
  North American build) and the game's own checks accept it. Otherwise the file stays where it is and the message says
  why, for example `jp.gci: JP save, build is US` or `x.gci: save header is damaged`.
- Your current save is copied first to **`sdmc:/3ds/ttyd/backup/`**, named `<save name>-<date>-<time>.gci`. To go back,
  copy that file into `card/` under the name `01-G8ME-mariost_save_file.gci` (your region's letters) while the game is
  closed.
- The imported file is renamed `<name>.gci.imported`, so it is not imported again. If there were several `.gci` saves,
  the newest one is imported and the others are renamed `.gci.skipped`.

A save made by the port works in Dolphin too: copy `card/01-G8ME-mariost_save_file.gci` into Dolphin's `Card A` folder
or import it with the Memory Card Manager.

## Stereo 3D

The 3D effect follows the 3D slider; Options > Display > 3D effect turns it off. The port draws the scene once and
makes the second eye's picture from the depth buffer (it does not draw the scene twice). It is tested in the Azahar
emulator; its cost and depth settings are not yet measured and tuned on a real console.

## Known issues

- **Frame rate.** The GameCube runs the game at 60 frames per second in the field and in battle. The port does not
  reach that yet; the performance work continues.
- **Tested mostly in an emulator.** Real-console behaviour (start-up time, sleep mode, HOME Menu, 3D) is checked only
  in part.
- **Japan and Europe builds** have had less in-game testing than the North American build.
- The Japanese build's system font comes from the 3DS system font; a character the 3DS font does not have stays blank.
  The game shows this font only on a few system screens.
- The game's own bugs are kept as they are ([docs/KNOWN_GAME_BUGS.md](../docs/KNOWN_GAME_BUGS.md)).
- Rumble does nothing (the 3DS has no rumble).

## Problems and bug reports

- A message on a black screen names the problem (no disc image, wrong disc, damaged image, not enough memory); press
  START to leave. The table of messages is in the user guide.
- After a crash the report is in `sdmc:/3ds/ttyd/crash.txt`. With Debug mode on, the log of the last run is
  `sdmc:/3ds/ttyd/latest.log`.
- A bug report should have: what you did, the build string (bottom row of the bottom screen), the console model, the
  Luma3DS version, and `crash.txt`. Do not send your disc image.

## Building from source

The build needs Linux (or Windows with `tools/port3ds/build.ps1`), Docker and Python 3. Docker builds the pinned
devkitARM image on first use. No disc image is needed to build.

The ctr-devkit (crash handler, updater, supervisor) is a git submodule at `libs/ctr-devkit`. Clone with
`git clone --recurse-submodules <url>`, or in an existing clone run `git submodule update --init`. A `git worktree`
(and every agent worktree) starts with the folder empty: run `git submodule update --init libs/ctr-devkit` in it
before the first build (`build.sh` stops with this hint if the folder is empty). See `docs/CTR_DEVKIT.md`.

```sh
tools/port3ds/build.sh                   # North America (G8ME01): build/3ds/game/ttyd.cia and ttyd.3dsx
tools/port3ds/build.sh . -DREGION=JP     # Japan (G8MJ01): build/3ds/game_jp/
tools/port3ds/build.sh . -DREGION=PAL    # Europe (G8MP01): build/3ds/game_pal/
tools/port3ds/build.sh --dev --no-cia    # faster development build, 3dsx only
python3 tools/port3ds/release.py         # all three regions, release package in build/release/<version>/
```

The build never reads game data and never puts game data into its outputs: image arrays of the game are checked
empty after every link (`tools/port3ds/check_image_arrays.py`), and `release.py` refuses an output that looks like a
disc image. More: [docs/PORT_3DS_TESTING.md](../docs/PORT_3DS_TESTING.md), [docs/RELEASE.md](../docs/RELEASE.md).
