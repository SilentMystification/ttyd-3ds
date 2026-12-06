# Changelog

The version is in `port3ds/VERSION`; the release steps are in [docs/RELEASE.md](docs/RELEASE.md).

## 0.1.0 (unreleased)

First release of the Paper Mario: The Thousand-Year Door port for the New 3DS. It runs the decompiled game code on the 3DS and reads all game data from the player's own GameCube disc image.

- **Regions:** US (G8ME01), JP (G8MJ01) and PAL (G8MP01) builds, each a CIA and a 3dsx. A build refuses another region's disc with a message. JP and PAL in-game testing needs those discs and is not done yet.
- **Install:** one CIA per region; the disc image goes to `sdmc:/3ds/ttyd/` (any file name; `.iso`, `.gcm`, `.ciso`, `.gcz`; found by its header). No conversion step: models, maps and textures are converted while playing.
- **Graphics:** GX translated to the PICA200 (display-list cache, draw merging, unlit fast path, vertex-shader path under test), a real THP movie decoder.
- **Audio:** MusyX on NDSP.
- **Saves:** big-endian, GameCube- and Dolphin-compatible; old port saves are migrated.
- **Options menu:** SELECT or the touch button, stored in `sdmc:/3ds/ttyd/options.txt`.
- **Tools:** crash reports and over-the-air CIA update (`ctr-devkit`), deterministic mode, a GameCube debug DOL and `gw_diff.py` for comparing with Dolphin, map sweep, galleries, profilers.
- **Tested** in the Azahar emulator; the first hardware session is still to come, so real-console behaviour is unverified.
- **Save import:** a Dolphin or GameCube `.gci` save copied into `sdmc:/3ds/ttyd/` is imported at the next start or from Options > Settings > Import .gci save; the replaced save is copied to `sdmc:/3ds/ttyd/backup/` first, and the result shows on the bottom screen.
- **Japanese system font:** drawn from the 3DS system font; the release package has no `res/` folder and no font.
- **PAL game language:** Options > Settings > Game language (System, or one of the five) applies at the next start.
- **Map on the bottom screen:** row 6 shows the area and map ("Rogueport - gor_01"). During a map change it shows the area names of the old and new map, and row 8 shows "gor_01 -> tik_01 (entrance w_bero)"; row 8 is empty again after the load.
- **Player README:** `port3ds/README.md`, packaged as `README.md`.
- **Stereo 3D:** one render, the second eye reprojected from depth; follows the 3D slider (console tuning pending).
- **Known problems:** the `gon_02` "struck first" black bar; the `hei_01` battle start is 2 frames late; frame rate is below the GameCube's while the performance work continues.
