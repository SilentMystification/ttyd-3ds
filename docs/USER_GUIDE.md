# Paper Mario: The Thousand-Year Door on New 3DS: user guide

This guide is for players. It tells you how to install the port and play it.
Developers should read [BUILDING.md](BUILDING.md) and [PORT_3DS_TESTING.md](PORT_3DS_TESTING.md) instead.

Facts in this guide come from the port's source code. A fact the code does not prove is marked **(unverified)**.
At the time of writing the port had been run only in the Azahar emulator, not on a real console, so anything about
real hardware is unverified.

## What you need

- A **New 3DS, New 3DS XL or New 2DS XL**. An Old 3DS or Old 2DS cannot run the port. It shows a message and stops.
- **Custom firmware** (Luma3DS) on the console, and **FBI** to install the file.
- An SD card with free space for the disc image (about 1.4 GB).
- **Your own copy of the game**: a disc image you dumped yourself from your own disc.
  - The port contains **no game data**. It reads everything from your disc image.
  - The image must be a plain `.iso` (a full GameCube disc image). Compressed or trimmed formats such as RVZ, GCZ,
    CISO or NKit are not read. Convert them to `.iso` first (Dolphin can do this: right-click the game, Convert).
  - The port checks the game ID. There is one build per release, revision 0: **US (G8ME01)**, **JP (G8MJ01)** and
    **PAL (G8MP01)**. A build only starts with the disc it was made for. The JP and PAL builds have had less in-game
    testing than the US build.

## Installing

1. Get the CIA for your disc's region, `ttyd-3ds-<version>-us.cia` (or `-jp`, `-pal`). Check it against `SHA256SUMS`.
2. Install it with FBI. Either:
   - copy `ttyd.cia` to the SD card, open FBI, choose SD, find the file, and choose Install CIA; or
   - in FBI choose Remote Install, then Receive URLs over the network, and send the file from a computer.
3. Make the folder `sdmc:/3ds/ttyd/` on the SD card if it is not there yet. The port also makes it on first start.
4. Copy your disc image to **`sdmc:/3ds/ttyd/`**. The name does not matter: any file name; the game reads the game ID and revision from the image header, not from the name. Plain `.iso`/`.gcm` (also `.nkit.iso`), `.ciso` and `.gcz` images work; `.rvz` and `.wia` are not supported yet (the log names them as unsupported). Images for the other regions can stay beside it: the game uses the one for the CIA's region. If two images fit, it uses the one named on the first line of `sdmc:/3ds/ttyd/disc.txt`, else the newest file. The log (`latest.log`) lists every image it looked at and why each was refused.
5. Start **TTYD 3DS** from the HOME Menu.

No other file is needed: the Japanese build draws the GameCube system font from the 3DS's own system font.

The CIA is the supported way to run the port. It sets the memory mode and the clock speed that the game needs.
The `.3dsx` file for the Homebrew Launcher may be refused for lack of memory. If you see "Not enough memory",
install the CIA.

## First boot

- The port looks at the disc images in `sdmc:/3ds/ttyd/`, picks the one for this build's region, checks it, and reads the file table. It then starts the game.
- There is **no separate conversion step** and no progress bar. The port converts models, maps and textures
  from the disc while you play, as the game loads them.
- You see the game's own logos, then the title screen.
- The bottom screen shows, from the top: five HUD lines (frame rate and frame time; CPU, GPU and render times; RAM use; video RAM use;
  the New 3DS extra RAM "QTM"), a separator, the scrolling log, another separator and, on the last row, the version and build number.
  This is normal.
- How long the start takes on a real console is unverified. In Azahar the title screen appears
  after about 800 game frames.
- If something is wrong with the disc image or the SD card, you see a black text screen. See Troubleshooting.

## Controls

The game sees one GameCube controller. The 3DS maps to it like this:

| 3DS | GameCube |
| --- | --- |
| A, B, X, Y | A, B, X, Y |
| START | START |
| D-pad | D-pad |
| Circle Pad | Control stick |
| C-stick (New 3DS) | C-stick |
| L | L (fully pressed) |
| R | R (fully pressed) |
| ZR | Z |

- ZL does nothing by default (you can give it a job in the Options menu).
- In the game itself the touch screen is not used, except that touching the status lines on the bottom screen opens the Options menu (below).
- Rumble does not exist on the 3DS, so the game's rumble option does nothing.
- The game's own soft reset (hold B, X and START) is unverified.

### Options menu

Press **SELECT**, or touch the HUD lines at the top of the bottom screen (the first line shows an **[Options]** label on the right when it has room).
While **Debug mode** is on, **ZL + SELECT** opens the menu at the Debug tab.
The game pauses while the menu is open and receives no input. The top screen shows the last frame, greyed and darker, and all sound is muted
(it fades out over a few milliseconds); both come back when you close the menu.

While the menu is open it covers the whole bottom screen (the status lines and the log are hidden). The log keeps collecting in the
background; when you close the menu the status lines and the last 28 log lines are painted back exactly as they would have been.

The top row is the tab bar: **Settings | Ctrl (Controls) | Display | Sound | Perf (Performance) | Cheats | Debug**, the current tab between
**[ ]** brackets. The Debug tab is there only while Debug mode is on. The second row shows the full name of the tab and **[ Close ]**.
The three rows above the bottom show help for the selected row (Settings and Debug tabs), the next row the result of the last action or
a note such as **Debug mode applies after Reboot Game**.

- **L / R** change the tab. **Up / Down** move. **Left / Right** or **A** change a value or run an action. **B** or **SELECT** closes it.
- With the touch screen, tap a tab to open it, tap a line to change it (as **A**), tap **[ Close ]** to close.
- Changes apply at once and are saved when you close the menu.
- **Reboot Game** and the two exits need **A** twice (the row shows `A again`); any other key or move cancels.

| Tab | Row | Values |
| --- | --- | --- |
| Settings | Reboot Game | The GameCube reset button: the game runs its own reset (the screen goes black, the sound stops, a save in progress finishes), then the port starts the game again from the start. A CIA starts again at once; a 3dsx returns to the Homebrew Launcher, which may start it again. As on the GameCube, the game ignores the reset at a few moments in battle. The row shows `needed` when a changed setting applies only at the next start |
| Settings | Exit to Home Screen | Saves the options, waits for a save in progress, and closes the game as the HOME Menu's **Close** does. A 3dsx can only return to the Homebrew Launcher that started it (the row shows `via hbmenu`) |
| Settings | Exit to Homebrew Menu | 3dsx: closes the game; the Homebrew Launcher comes back. CIA: closes the game and starts the Homebrew Launcher title (`hblauncher_loader`, title ID 000400000D921E00) when it is installed; otherwise the row shows `not available` |
| Settings | Debug mode | auto (default), on or off. One switch for every developer function: the Debug tab, the log (`latest.log`), the update server, the supervisor link, the crash watchdog and the test switches in `debug3ds.txt`. Off: none of them runs or uses memory (crashes still show the crash screen and write `crash.txt`). auto: on in a development build (`-dev` in the version), off in a release. Turning it off stops the log and hides the Debug tab at once; the threads stop at the next start. Turning it on in a game that started with it off applies at the next start: the status row then says **Debug mode applies after Reboot Game**. A `debug=` switch in `debug3ds.txt` wins over this row. This row is always there, so Debug mode can always be turned back on |
| Settings | Game language | PAL version only: System (default: the 3DS language; a language the game does not have gives English), English, Deutsch, Francais, Espanol, Italiano. The game reads it at start-up: a change applies after **Reboot Game**. The switch `lang=` wins over it |
| Settings | Resolution | The picture's resolution and shape (also on the Display tab). **GC Native** (default): the GameCube's 608x480, 4:3, with black bars at the sides. **GC Wide**: 800x480, fills the top screen: the same height of view as GC Native with more of the world at the sides (the HUD, menus and text windows keep their GameCube places in the middle; fades cover the whole screen). **3DS Native**: 304x240, 4:3 with bars: one EFB pixel per screen pixel, the fastest. **3DS Wide**: 400x240, fills the top screen like GC Wide, faster than it. **Performance**: the GC Native picture (4:3, with bars) drawn in a 400x304 EFB, the mode for 60 fps. The game plays exactly the same in every mode; only the picture changes. In the wide modes a few scenes built only for 4:3 show their edge at the sides (the prologue's title ocean), and windows that slide in from outside the 4:3 view are visible while they slide. Applies when you leave the menu (the EFB changes size between two frames); GC Wide from another boot mode, and the other way, applies after **Reboot Game** (the row and the Settings status show it as needed). The switch `resmode=0..4` wins over it |
| Settings | Import .gci save | Imports a `.gci` save put in `sdmc:/3ds/ttyd/` (see Saves, "Importing a save"). The first **A** looks for one and shows what it found (or why a file cannot be used); the second **A** restarts the game, which imports it at the start |
| Controls | GC A, B, X, Y, Z, L, R, Start | the 3DS button that presses it: A, B, X, Y, L, R, ZL, ZR, START or none. Several GameCube buttons may share one 3DS button |
| Controls | C-stick is | C-stick nub (default), or D-pad. With the D-pad as the C-stick the D-pad no longer sends GameCube D-pad presses, and the C-stick nub does nothing |
| Controls | Reset to defaults | puts the tab back to A, B, X, Y, ZR = Z, L, R, START and the C-stick nub |
| Display | 3D effect | off or on (default on). On: the 3D slider sets the depth. The scene is drawn once and the second eye's picture is made from the depth buffer. Tested in Azahar; on a console unverified |
| Display | Bottom screen HUD | off, FPS only (first line), or full (default; Debug mode only, else FPS only). The time since the game started ("uptime 1:23:45") is always at the bottom right of the bottom screen, in the menu too. Only the five HUD lines change; the separators, the log and the build row stay |
| Display | Texture filter | game (default), linear, mip or nearest. game: the filtering the game itself asks for. linear: smooth (bilinear) textures everywhere. mip: smooth textures plus smaller pre-shrunk copies (mipmaps) of each texture, which calms the shimmer of distant floors and walls on the small top screen; uses about a third more texture memory and makes a texture's first appearance a little slower. nearest: sharp blocky texels, for comparison. Screen effects, text-sized strips and lookup textures always keep the game's own filtering |
| Display | Quality | auto (default), high or fast. Stored only; later speed features will read it |
| Sound | Master volume | 0 to 100 percent in steps of 10 (default 100) |
| Performance | Quality mode | the same setting as Display / Quality |
| Performance | FPS / perf HUD | the same setting as Display / Bottom screen HUD |
| Cheats | (see below) | switches and one-shot actions, all off by default; see "Cheats" |
| Warp | (see below) | go to any map of any area; see "Warp and Battles" |
| Battles | (see below) | start a battle of the area you are in, bosses too; see "Warp and Battles" |
| Debug | Log level | error, warn, info or debug: what the log keeps |
| Debug | Screen log level | error, warn, info or debug: what the bottom screen log shows (default warn) |
| Debug | HUD full stats | on: the HUD's full view (frame times, heap, VRAM, QTM); off: FPS only. The same setting as Bottom screen HUD |
| Debug | Dev server | on or off: the update server for unattended access from a PC (`libs/ctr-devkit/devupdate/devupdate.py`, TCP port 5050). Kept in `options.txt` at once, so a HOME Menu start of the CIA has it too. While it runs the status row shows the console's IP address and port; a change applies after **Reboot Game** |
| Debug | Luma module | the ctr-devkit supervisor: not installed, installed or running. **A** installs it from `sdmc:/3ds/ttyd/queue/ctrdk-supervisor.cia` (put there with `devupdate.py files put`), or removes it; the status row shows the result. The boot switch `svinstall` does the same install without anyone at the console |
| Debug | Warp to / Warp now | choose a map (every map of the game's world table except the test and stage-set areas), then go there. Warping can break the story. Do not use it in a save you care about |
| Debug | Relaunch now | restarts the game at once with the current switches (as `devupdate.py restart`), so a changed option or the update server takes effect |

- The options are kept in **`sdmc:/3ds/ttyd/options.txt`**, a small text file, not in your save. The cheats are kept in **`sdmc:/3ds/ttyd/cheats.txt`**. Delete it to go back to the defaults.
  If it is damaged the port ignores it, writes a line to the log and uses the defaults. Files from earlier builds read unchanged.
- The developer Select menu of earlier builds (ZL + SELECT) is now the Debug tab; its Return to title is **Reboot Game**, its Exit is
  **Exit to Home Screen**, its Update server is **Dev server**.

### Cheats

The **Cheats** tab of the Options menu. Every cheat is **off** and every action waits for you: a new install, or a deleted `cheats.txt`, plays the unchanged game.

**The save stays clean.** The on/off switches are kept in **`sdmc:/3ds/ttyd/cheats.txt`**, a text file of their own (not in `options.txt`, and never in the memory card file that holds your save).
Delete the file, or use **Reset cheats (all off)**, and every switch is off again. The switches only act while the game runs, and the game does not know about them.
The actions are different: they change the running game's data (HP, coins, items and so on) once, as playing would, and the game keeps that data if you save afterwards.
So use an action in a save you do not mind changing (see the notes). Nothing is ever written to your save by the cheat code itself.

Switches (Left / Right or A):

| Row | What it does |
| --- | --- |
| Infinite HP | Mario's and every partner's HP stay full, in the field and in battle (full again after each frame, so a single blow larger than your whole HP can still end a fight) |
| Infinite FP | Mario's FP stays full |
| Infinite star power | Star power stays full |
| No battles | Touching an enemy starts no battle (the game's own `dbg_battleskip`) |
| Speed x2 | Mario walks and runs at twice the speed |
| Perfect action cmds | Every action command and guard succeeds, as with the Auto Command badge, which it uses |
| Moon jump | Hold **A** in a jump and Mario keeps rising; let go and he falls as usual |
| Item (fill/spawn) | Not a cheat: picks the item (Mushroom, Super Shroom, Ultra Shroom, Life Shroom, Thunder Rage, Shooting Star, Fire Flower, Courage Meal) for the two rows below |

Actions (**A** runs one; the larger ones need **A** twice, the row shows `A again`). All but **End battle** need the field (not a battle):

| Row | What it does |
| --- | --- |
| Coins to 999 | Sets the coins to 999 |
| Max HP +5, Max FP +5, Max BP +3 | Raises the maximum by one level-up step (HP and FP up to 99, BP up to 99); HP and FP are refilled |
| Star points +10 | Adds 10 star points (up to 99) |
| Star piece +1 | Adds one star piece |
| All star powers | Gives every crystal star's power (maximum star power 700) and fills the star power |
| Ultra Boots, Ultra Hammer | Gives the item (boots and hammer level 3) |
| All partners | Every partner joins |
| All badges | Gives each badge you do not have (except two unused ones) |
| All key items | Gives each key item you do not have. This can upset story events (doors, scenes that check for an item). **A** twice |
| Fill items | Fills every item slot with the chosen item. **A** twice |
| Spawn item | Drops the chosen item over Mario |
| Save position, Load position | Remembers Mario's spot; loads it on the same map only |
| End battle | Ends the fight at once through the game's normal exit, with no rewards (no star points or coins). Battle only. **A** twice |

Notes:

- Max HP and the like change what the save would hold. If you want a save without them, do not save after using them, or keep a backup: **`sdmc:/3ds/ttyd/card/`** (see Saves).
- Cheats from the Paper Mario 64 port that the Thousand-Year Door has no counterpart for: Merlee's spell type and casts (Merlee's curse here is a different mechanic), fortress keys, star spirits' separate levels and frame advance.
- The Warp and Battles tabs are described below. The Debug tab keeps its flat **Warp to / Warp now** rows too (Debug mode only).

### Warp and Battles

Two tabs of the Options menu, after Cheats. Both work as nested lists: **A** opens a row, **B** goes back up one level (at the first list **B** closes the menu), and **Up / Down** move. The list you left is shown again with the cursor where it was.

**Warp.** The first list has a warning row, **Warping is dangerous.** (its help line adds **A warp can break the save file.**), then one row per area of the game (Rogueport, Rogueport Sewers, Hooktail Castle, Petal Meadows, Boggly Woods, the Great Tree, Glitzville, Creepy Steeple, Keelhaul Key, the Excess Express, the X-Naut Fortress, the Palace of Shadow, the Pit and so on). The value column shows the area's code and how many maps it has; a star marks the area you are in. **A** on an area lists its maps (the names the game itself uses, such as `gor_01`); **A** on a map warps there at the map's default entrance and closes the menu. A warp keeps your game as it is: the story, the items, the coins, the party and the badges do not change, and nothing is reset. Because of that a warp can put you at a place the story has not reached yet, and a map's scripts may then act oddly or get stuck. The warp is not a save: if you save afterwards, the save holds that place. Use a copy of your save (**`sdmc:/3ds/ttyd/card/`**) if it matters. A warp from the title screen starts a new game on that map.

**Battles.** The first list is the areas. The game stores the battles of an area (its "battle setups": the enemy group, the stage and the music, bosses included) in the area's own module, and the game has that module only while you are in the area. So:

- In the area you are in (its row says `here` and the number of battles), **A** lists its battles. Each row shows the number of the setup, the first enemy's name as the game stores it (for example `kuriboo`), `x3` for the number of enemies and `boss` when the battle uses a boss music track. **A** on a row starts that battle at once and closes the menu, the way the test switch `battle=` does it. It works in the field only. The first character on the map stands in for the enemy, so a character that fights may disappear if you win. A few setups at the top of a list are stage tests with no real enemy.
- Any other area has one row, **Warp to <first map>**. **A** warps there (the same warp as above); open the Battles tab again in the new area to see its battles.

Warping and starting a battle never change the story, as in the Paper Mario 64 port's Warp area and Start a Battle menus. The Paper Mario 64 port also has a separate **Story progress** folder on its Debug tab that sets the story point. This port does not have it. The menus of both tabs use the game's own data for the map names and the battle setups, so they work for the US, Japanese and PAL versions alike.

## Saves

- The port keeps your saves as files on the SD card, in the folder **`sdmc:/3ds/ttyd/card/`**.
- The game uses one memory card file. For the US release it is
  `01-G8ME-mariost_save_file.gci`. All four save slots are inside it.
- The folder acts as a memory card in slot A with 2043 free blocks.
  The game makes the file the first time you start a new file.
- The files use the same container as the GameCube memory card "GCI" format that Dolphin uses.
- **Back up** by copying the whole `sdmc:/3ds/ttyd/card/` folder to your computer. To restore, copy it back
  while the game is closed.
- **Moving saves between Dolphin and the port.** The port stores the save exactly as the GameCube does, so one
  file works in both. No conversion tool is needed.
  - To bring a save **into** the port, use the import (next section). Copying a `.gci` straight into
    `sdmc:/3ds/ttyd/card/` while the game is closed also works, but makes no backup: the port then uses the newer of
    two files that hold the same save.
  - To take a save **out**: copy `01-G8ME-mariost_save_file.gci` from the card folder into Dolphin's `Card A`
    folder, or import it in the Memory Card Manager (unverified: Dolphin steps).
  - The save must be from the same region as the port. A save from another region is ignored (see below).
  - Saves made by earlier port builds are read and converted on load. They are rewritten in the GameCube format
    the next time you save. The log says "card: converted a save from the old little-endian layout".
  - Back up before you try. Copy over a save you want to keep only after a backup.
  - Tested: saves from the paper-cut PC port (a different program) load, and the game's own checks accept the
    port's saves in the GameCube byte order. A save from a real GameCube or Dolphin has not been tried
    (none was available).
### Importing a save (.gci)

1. Export the save as a `.gci` file: in Dolphin, Tools > Memory Card Manager, select the save, Export GCI (a "GCI
   folder" card keeps the files in Dolphin's `GC/<region>/Card A/` folder already; unverified: Dolphin paths). From a
   real memory card, use a GameCube save tool that writes `.gci`. `.gcs` and `.sav` files must be converted to `.gci`
   first (Dolphin's Memory Card Manager can import them).
2. Copy it into **`sdmc:/3ds/ttyd/`**, the folder of the disc image (not into `card/`). Any name that ends in `.gci`
   (upper or lower case) works.
3. Start the game, or choose Options > Settings > **Import .gci save** and press **A** twice (the game restarts).

At the start, before the game reads the memory card, the port (`port3ds/game/card.c`, `port_card_import`):

- takes every `*.gci` file in `sdmc:/3ds/ttyd/` (at most 8 at a time) and keeps those that are a save of this
  build's release (game code G8ME, G8MJ or G8MP and maker 01), have all the blocks their header names, are named
  `mariost_save_file` inside, and whose header block passes the game's checksum test, with at least one save slot
  that passes it too. A save in the GameCube byte order (Dolphin) and a save of an earlier port build both qualify;
- of those, imports the newest (by the time stored in the file);
- copies the save it replaces (every file in `card/` that holds the same save) to
  **`sdmc:/3ds/ttyd/backup/<file name>-<YYYYMMDD>-<HHMMSS>.gci`**; if a backup cannot be written, nothing changes;
- writes the new file to `card/01-<game code>-mariost_save_file.gci` through a temporary file, and only then removes
  the old files;
- renames the imported file to `<name>.gci.imported` and any other qualifying file to `<name>.gci.skipped`, so a
  later start does not import them again. A file that does not qualify is left as it is.

The result is shown on the bottom screen for two minutes, on the row above the build number, in any Debug mode (one
line of 40 characters: a long file name is cut short; the log has it in full):

| Message | Meaning |
| --- | --- |
| Imported NAME, backup made | Imported; the old save is in `backup/` |
| Imported NAME, no old save | Imported; there was no earlier save |
| NAME: US save, build is PAL (any two regions) | The save belongs to another release; this build cannot load it |
| NAME: another game's save | The file is not from this game |
| NAME: not a Paper Mario save | The file has this game's code but is not the save file |
| NAME: file is cut short / not a GCI file / cannot be read | The file is damaged or not a GCI |
| NAME: save header is damaged / every save slot is damaged | The game would show the file as corrupted |
| Import stopped: backup failed | The SD card could not take the backup; nothing changed |
| Import failed: cannot write card/ / cannot rename in card/ | The SD card could not take the new file; the old save is kept (after a failed rename the new file is `card/import.tmp`) |

To undo an import, copy the backup into `card/` under the name `01-G8ME-mariost_save_file.gci` (your region's game
code) while the game is closed, and remove the imported file from `card/`. The log (`latest.log`, Debug mode) has one
line per file looked at, starting `card: import:`.

### Other save facts

- A save from another region is ignored. The log says, for example, "a JP save (G8MJ), this build reads G8ME saves".
  The game then shows no such save.
- A file that is shorter than it should be is ignored. The log says so.

## Troubleshooting

### Messages on a black screen

The port shows these and waits for START. Press START to leave.

| Message | What to do |
| --- | --- |
| This port needs a New 3DS, New 3DS XL or New 2DS XL. | Use a New 3DS family console. |
| The SD card cannot be used (missing or write-protected). | Put in the SD card. Make sure it is not write-protected. |
| No disc image found. Copy your Paper Mario: The Thousand-Year Door disc image (G8ME01) to sdmc:/3ds/ttyd/ | Put the image in that folder. Any file name works. |
| No disc image for G8ME01 (US) in sdmc:/3ds/ttyd/. NAME: REASON | The folder has disc files, but none is the right game and revision for this build. The line names one file and why it was refused (other region, revision, unsupported format such as RVZ, damaged file). |
| The disc image cannot be read. | Check the file. Copy it again. |
| The disc image is not the right game: found X, this build needs G8ME01. | Wrong game or wrong region. This message is rare now: the port skips images of other regions on its own. |
| This build supports revision 0 of G8ME01; the image is revision N. | Use a revision 0 disc image. |
| The disc image's file table cannot be read. / is damaged. | The image is damaged or cut short. Dump or copy it again. |
| Not enough memory: heap ... linear ... Install the CIA and start it from the HOME Menu. | Install the CIA instead of using the `.3dsx`. |

### The game stops or shows a crash screen

- The port has a crash handler. It shows a report on the screen. Press START to exit.
- It also saves the report to **`sdmc:/3ds/ttyd/crash.txt`**. The file keeps old reports, and new ones are added to the end.
- The normal log of the last run is **`sdmc:/3ds/ttyd/latest.log`**.
- A watchdog ends a run that stops responding for 10 seconds, and reports it as a crash.

### Saves

- A slot that says **File corrupted. This file must be erased.** failed the game's own check.
  The game keeps two copies of each slot. It shows the slot as corrupted only when both copies fail.
  Use Erase Data on that slot, then start a new game in it. Restore a backup if you have one.
- A save that does not match its checksums shows as corrupted. If a Dolphin save does this, copy it again
  and check that it is the same region.

### Making a bug report

Please include:

1. What you did, and what you expected.
2. The build string. It is the first line of `latest.log`, like `TTYD 3DS build #240 f4b3cc42`, and it is shown on the error screens.
3. Your console model (New 3DS, New 3DS XL, New 2DS XL) and your Luma3DS version.
4. Where in the game it happened (say what you were doing or where; the build number is on the last row of the bottom screen).
5. The files `sdmc:/3ds/ttyd/crash.txt` and `sdmc:/3ds/ttyd/latest.log`.
6. Do not send your disc image or your save files unless asked. They contain nothing the port needs for a bug report
   except when the bug is about saves.

## Legal

This port needs your own copy of the game. It contains no game data and does not help you get one.
It is a fan project. It is **not affiliated with or endorsed by Nintendo** or Intelligent Systems.
"Paper Mario" and "The Thousand-Year Door" belong to their owners.
