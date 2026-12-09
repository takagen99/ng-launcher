# Neo Geo Launcher – Manual

This manual explains the menus, where each option lives, the controls, and how to start games from the
command line or from Steam. For installation see the [README](../README.md#installation).

- [Controls in the menus](#controls-in-the-menus)
- [The library](#the-library)
- [Main menu and settings](#main-menu-and-settings)
- [Game options and game settings](#game-options-and-game-settings)
- [Playing](#playing)
- [The in-game menu](#the-in-game-menu)
- [Home mode (AES) and arcade mode (MVS)](#home-mode-aes-and-arcade-mode-mvs)
- [Command line](#command-line)
- [Steam and other frontends](#steam-and-other-frontends)
- [Files and folders](#files-and-folders)
- [Where is …?](#where-is-)

## Controls in the menus

All menus (library and in-game) work with a gamepad or the keyboard; no mouse is needed.

| Action | Gamepad | Keyboard |
|---|---|---|
| Move | D-pad or left stick | arrow keys |
| Change a value | left / right | left / right |
| Confirm (A) | A | Enter or Space |
| Back (B) | B | Esc or Backspace |
| Cycle list filters (library) | Select / Back | Tab |
| Game options (Y, library) | Y | F2 |
| Jump to previous / next letter (library) | LB / RB | Page Up / Page Down |
| Previous / next page of games | LT / RT | |
| Main menu (library) | Start | Esc |

The bottom line of every page names the buttons that do something there, and the grey line above it explains
the selected row.

## The library

The start page lists every game found in your ROM folders. Each row shows the system (`CD` or `MVS` for
cartridges), the title and the translation status:

| Status | Meaning |
|---|---|
| *native* | translated; the game runs as compiled code |
| *translating* / *queued* | the translation is running or waiting |
| *interpreter* | not translated yet; the game plays in the interpreter (works, uses more CPU) |
| *failed* | the translation failed; the game options show why (*Error*) and offer *Translate again* |

Highlight *Error* in Game Options to see the path to the game's `recomp.log` and press **A** to copy it.
If the build failed, the log contains the full compiler or linker diagnostic.

- **A** starts the selected game.
- **Y** or **right** opens its [game options](#game-options-and-game-settings).
- **Select** switches the filter: all games, favourites, recently played, Neo Geo CD, AES/MVS cartridges, native,
  not translated. The title line shows the filter and how many games it lists.
- **LB / RB** jump to the previous or next first letter.
- **LT / RT** move back or forward by one visible page.
- **Start** (keyboard: Esc) opens the main menu.

Favourites are marked with `*`.

## Main menu and settings

**Main menu** (Start in the library):

| Entry | What it does |
|---|---|
| Back to the games | closes the menu |
| Translate all games | queues every game that has no native library yet; they are translated one after the other |
| Settings | see below |
| Updates | check GitHub for a stable release and install it from the launcher |
| Rescan folders | looks for new or removed games in the ROM folders |
| Quit launcher | closes the library; a translation that is running finishes in the background |

**Updates:** choose *Check for updates*, then *Install and restart* when a newer stable release is available.
This works with the Linux AppImage and the portable Windows ZIP. The launcher checks the download's SHA-256
checksum and restarts from the same path. Your settings, saves and translations stay in their existing
folders. Wait for queued translations to finish before installing an update.

**Settings** (*Main menu → Settings*):

| Section / entry | Values | Notes |
|---|---|---|
| **ROM folders** | one row per folder | select a folder to remove it |
| Add folder | folder browser | starts beside the launcher EXE or AppImage. Use *Drives* on Windows to switch drives. Add folders with CD images (`.chd`, `.cue`), cartridge sets (`.zip`, MAME/FBNeo names) and `.neo` files |
| **Games** | | |
| Default region | Japan, USA, Europe | language, texts and censorship; can be changed per game |
| Cartridge system | Home (AES), Arcade (MVS) | see [Home and arcade mode](#home-mode-aes-and-arcade-mode-mvs); per game in the game settings |
| Free play (arcade) | On, Off | arcade mode only: on = Start begins a game, off = insert coins first |
| Window scale | 1×–8× | window size of games |
| Start fullscreen | Off, On | library and games |
| Controls | page | keyboard and gamepad bindings, see [Controls](#controls) |
| Text size | Small, Medium, Large | size of the library text |
| My presets folder | folder browser | an extra folder with your own RetroArch slang shader presets |

All settings are saved immediately.

## Game options and game settings

**Game options** (Y on a game):

| Entry | What it does |
|---|---|
| Play | starts the game |
| Game settings | region, system, CPU speed and the game's soft DIP switches (below) |
| Controls | keyboard and gamepad bindings for this game |
| Favourite | No, Yes |
| Translate now / Translate again | builds the native library in the background (shown when the game is not native) |
| Retranslate | rebuilds the native library (shown when the game is native) |
| Remove from queue / Cancel translation | shown while the game waits for or is in translation |
| Play in interpreter | starts the game without translated code (reference mode) |
| Info | status, error (if failed), system, play time, last played, year, manufacturer, set name |

**Game settings** (*Game options → Game settings*):

| Entry | Values | Notes |
|---|---|---|
| Region | Default, Japan, USA, Europe | *Default* follows *Settings → Default region* |
| System | Home (AES), Arcade (MVS) | cartridges only; preset from *Settings → Cartridge system* until changed here |
| CPU speed | Original, 125 %, 150 %, 200 %, 300 % | overclocks the main CPU against slowdown (e.g. Metal Slug 2); not as on the hardware, some games may behave differently |
| *the game's soft DIPs* | as the game defines them | e.g. difficulty, lives, play time, blood, continue; read from the game itself, so they differ per game |
| Reset to defaults | | back to the game's own defaults |

The same region, CPU speed and soft DIP settings are also in the in-game menu (*Game settings*). CPU speed
takes effect at once; for the others *Apply and restart* restarts the game with them.

## Playing

### Controls

Default assignment (changeable under *Settings → Controls* or in the in-game menu):

| Neo Geo | Player 1 keyboard | Player 2 keyboard | Gamepad |
|---|---|---|---|
| Up / Down / Left / Right | arrow keys | I / K / J / L | D-pad |
| A / B / C / D | A / S / D / F | 7 / 8 / 9 / 0 | X / A / Y / B |
| Start | Enter | 2 | Start |
| Select | Backspace | 3 | Back / Select |
| Coin (arcade mode) | 5 | 6 | – (Select inserts coins in arcade mode) |
| A+B / C+D | – | – | RB / LB |
| B+C, A+B+C | – | – | – |

The first gamepad belongs to player 1, the second to player 2. The controls page has one page per player with
a keyboard and a gamepad section: select a row, press A, then press the new key or button. *Reset player N*
and *Reset all to defaults* restore the assignment above. Button combinations (A+B, C+D, B+C, A+B+C, A+B+C+D) can be
put on a single key or button.

The library recognizes Kizuna Encounter ZIP and .neo files by their program ROM and lists both arcade board
variants from the same file. Choose *4 Way Battle Version* to boot in four-player arcade mode. Gamepads are
assigned in connection order. Players 1 and 3 share one station and players 2 and 4 share the other.
Start with player 1 or 2 and choose the team size in the game. Players 3 and 4 can also be assigned keyboard
bindings in *Controls*. Settings and save states are separate for the two variants. To select the four-player
board from the command line, add `--four-player`.

To keep different layouts per game, open *Game options → Controls* or *Controls → This game* in the in-game menu.
The first change takes a copy of the global layout and saves it for this game. Changes apply immediately.
Choose *Use global controls* to remove the override and follow the global layout again.

### Keys while playing

| Key | Action |
|---|---|
| Esc or F1 | open / close the in-game menu |
| Gamepad Select + Start, or Guide/Home | open / close the in-game menu (Guide only if not mapped to a button) |
| F5 / F8 | save / load the current save state slot |
| F6 / F7 | previous / next save state slot |
| Tab (hold) | fast forward |
| F11 | fullscreen on / off |
| F12 | screenshot (`neogeo-launcher_screenshot.ppm` in the current folder) |

## The in-game menu

| Entry | What it does |
|---|---|
| Resume | back to the game |
| Save state / Load state | 10 slots per game; left/right choose the slot, A opens the slot list (with the time of each save) |
| Display | shader, picture and frame rate (below) |
| Volume | 0–100 % |
| Controls | keyboard and gamepad bindings for this game or the global layout |
| Game settings | region, CPU speed and soft DIPs; *Apply and restart* |
| Restart game | starts the game from the beginning |
| Quit to library | ends the game (when started from the command line or Steam: closes it) |
| Quit launcher | closes the game and the library |

**Display:**

| Section / entry | Values | Notes |
|---|---|---|
| **Shader** | Off, On | CRT shaders through librashader |
| Preset | preset browser | the bundled crt-guest-advanced, crt-royale and other CRT presets, and *My presets folder* |
| Shader settings | page | *Panel & mask* (subpixel layout and the preset's mask options), *All parameters*, *Reset parameters* |
| Save for | All games, This game | whether the shader choice is the default or only for this game |
| **Picture** | | |
| Default picture width | Auto, 304 pixels, 320 pixels | 304 removes 8 pixels from each side before shaders. 320 shows the full width and is the default. |
| This game width | Global, Auto, 304 pixels, 320 pixels | Global follows the default picture width. |
| Scaling | Fit, Integer | integer = sharp whole-number scaling, with borders |
| Fullscreen scale | Auto, 1×–20× | caps integer scaling in fullscreen. Auto uses the largest scale that fits. |
| Aspect ratio | 4:3, Square pixels, Stretch | |
| Filter | Sharp, Smooth | without shader |
| Fullscreen | Off, On | saved for the library and all games |
| Frame rate | Original (VRR), 60 Hz (vsync), Auto | original = 59.60 Hz (arcade mode 59.19 Hz) for VRR screens; 60 Hz = no tearing on any monitor, the game runs slightly faster; auto = original from 100 Hz displays up |
| **Menu** | | |
| Text size | Small, Medium, Large | |

Auto uses the known visible width for cartridge sets and 320 pixels for CD games and unlisted sets. The
library also offers Picture Width in Settings and under Game Options > Game Settings.
For a smaller centered picture in fullscreen, select Integer scaling and set a Fullscreen scale such as 2×.
The cap applies with 4:3 and Square pixels. If needed, the launcher uses a smaller scale to fit the screen.

## Home mode (AES) and arcade mode (MVS)

Cartridge games run in one of two modes:

- **Home mode (AES)**, the default: as on the home console. Games use their home versions (e.g. options menus,
  unlimited or selectable continues).
- **Arcade mode (MVS)**: as on an arcade board. The attract mode shows *insert coin*, a coin brings up the title
  screen with its countdown, starting and continuing costs credits. Some games differ: difficulty, texts,
  endings, how-to-play screens.

Neo Geo CD discs always run as Neo Geo CD.

Where to choose: *Settings → Cartridge system* for all games, *Game options → Game settings → System* for one
game. A change takes effect the next time the game starts.

In arcade mode:

- **Free play** (default on): Start begins a game, no coins needed. With free play off, insert coins with *Coin*
  (keys 5 / 6) or *Select*; coin slot 1 gives 1 credit per coin, coin slot 2 gives 2.
- High scores and other data the game keeps in the board's backup memory are kept per game.
- Save states made in arcade mode load only in arcade mode, and home mode states only in home mode.
- Not reproduced: the MVS BIOS menus (test mode, bookkeeping, coin settings).

### BIOS file (optional)

The launcher needs **no BIOS file**: the console's system functions are built in. A BIOS file only adds two
things, and nothing else changes with or without it:

- **The BIOS logo.** About 90 cartridge games leave their "NEO·GEO MAX 330 MEGA PRO-GEAR SPEC" logo to the
  console's BIOS. With a BIOS file it is shown: in home mode once at power on (Start skips it), in arcade mode
  at power on and between the demos, followed in the US region by the "Winners don't use drugs" screen and in
  the Japan region by its warning (a coin ends it). Without a BIOS file these games start straight with their
  intro. Games that draw their own logo (KOF 98–2002, Garou, Metal Slug X–5 and others) show it either way.
- **The BIOS's number tables** (sine, angle and random table that some games read for movement or "random"
  choices) come from the file instead of the built-in copies.

Only this picture and table data is read; no BIOS code runs.

For cartridges the launcher checks the game's own ZIP first (FBNeo sets include the BIOS files), then
`neogeo.zip`, then `aes.zip` in the same folder as the game, then loose files in the game's folder or up to two
folders above it (as in `.neo` collections). Accepted files (checked by checksum):

| file | BIOS |
|---|---|
| `sp-s2.sp1` | MVS arcade board, version 2 |
| `sp-s.sp1` | MVS arcade board, version 1 |
| `sp-e.sp1` | MVS arcade board (1-slot) |
| `neo-epo.bin` (loose also `neo-epo.sp1`) | AES home console (export) |
| `sfix.sfix` | the BIOS's character set (for the "Winners don't use drugs" screen) |
| `000-lo.lo` | the zoom table ROM of the console (without it shrunk sprites use an approximation) |

All four BIOS versions contain the same logo; it does not matter which one is found, and the region still
comes from the launcher's *Region* setting. Other BIOS versions (US `sp-u2.sp1`, Japan, Asia `asia-s3.rom`,
`neo-po.bin` and others) keep the logo data at other places and are not used.

For CD games the launcher looks for `neocd_z.rom` or `neocd.bin` beside the disc image and up to two folders
above it. It then checks its existing working-directory locations. Use `--bios <file>` to choose an explicit
file. If a valid file is found, the built-in BIOS uses its data tables. Otherwise it generates its own tables.

**UniBIOS:** not used. The Universe BIOS is a third-party BIOS whose features (its menus, cheats, region and
mode switching) are BIOS code, which the launcher does not run – and the launcher already has its own settings
for region, home/arcade mode and the game's options. Its files are skipped; the logo then comes from one of
the files above if the folder has one.

**DIP switches:** a BIOS file contains no settings, so reading it changes none. What the BIOS and the board
switches do on real hardware is done by launcher settings instead:

- the game's **soft DIP switches** (difficulty, lives, time, blood …), set on a real console or MVS in the BIOS
  menu: *Game options → Game settings* in the library, or *Game settings* in the in-game menu;
- **free play** (an MVS board switch): *Settings → Cartridge system* / *Game settings → System*;
- **region** (on hardware fixed by the BIOS version): the *Region* setting;
- fixed, not adjustable: coin slot 1 gives 1 credit per coin and slot 2 gives 2 (factory setting of an MVS);
  the other board switches (test mode, cabinet type, link) are off. The MVS BIOS menus (test mode,
  bookkeeping, coin settings, clock) are not reproduced.

## Command line

```
neogeo-launcher                          the library
neogeo-launcher <game> [options]         start one game directly
neogeo-launcher --version                print the version
```

`<game>` is a cartridge set (`mslug.zip`), a `.neo` file or a disc image (`.chd` or `.cue`), with its full path. On Windows the
program is `neogeo-launcher.exe`, on Linux the AppImage (`./NeoGeoLauncher-<version>-x86_64.AppImage <game>`).

A game started this way uses everything set in the library: region, system, soft DIPs, shader, controls,
display settings and the translated game (an untranslated game plays in the interpreter and is translated in
the background, as from the library). Play time counts as well. Options given on the command line win over the
saved settings for this start only:

| Option | Meaning |
|---|---|
| `--fullscreen` | start in fullscreen |
| `--scale N` | window scale (1–8) |
| `--region jp\|us\|eu` | region |
| `--aes` / `--mvs` | home mode / arcade mode (cartridges) |
| `--free-play 0\|1` | free play off / on (arcade mode) |
| `--cpu-speed PERCENT` | main CPU overclock, 100 to 400 (100 = original) |
| `--dip N=V` | soft DIP setting N to choice V, both counted from 0 (`OPT` lines of `--print-dips`) |
| `--count N=V` | soft DIP number N (lives, play time …) to value V (`COUNT` lines of `--print-dips`) |
| `--interpreter` | play without the translated code |
| `--no-auto-recomp` | do not translate in the background |
| `--save-dir <folder>` | folder for memory card and arcade backup data |
| `--print-dips` | list the game's soft DIP switches and exit |
| `--export-neo <file>` | write the cartridge set as a `.neo` file (Geolith/NeoSD layout) and exit |

Examples:

```
neogeo-launcher ~/roms/neogeo/mslug.zip --fullscreen
neogeo-launcher ~/roms/neogeo/kof98.zip --mvs --free-play 0
neogeo-launcher "D:\ROMs\Neo Geo CD\Samurai Shodown RPG.chd" --region us
```

Leave the game with the in-game menu (*Quit to library* or *Quit launcher*) or by closing the window.

## Steam and other frontends

Every game can get its own Steam entry (or an entry in Playnite, LaunchBox, ES-DE, Lutris …) by starting the
launcher with the game as argument.

**Steam on Windows**

1. *Games → Add a Non-Steam Game to My Library → Browse…* and choose `neogeo-launcher.exe`.
2. Right-click the new entry → *Properties*:
   - rename it to the game's title,
   - *Launch options*: the game's full path in quotes, e.g. `"D:\ROMs\NeoGeo\mslug.zip" --fullscreen`.
3. Repeat for each game (add the launcher again for every entry).

**Steam on Linux and Steam Deck**

1. Make the AppImage executable once (`chmod +x`, or *Properties → Allow executing* in the file manager).
2. In desktop mode: *Games → Add a Non-Steam Game to My Library → Browse…*, choose the AppImage (set the file
   type filter to *All files*).
3. *Properties*: rename the entry, *Launch options* `"/home/<you>/roms/neogeo/mslug.zip" --fullscreen`.
4. Under *Compatibility*, leave *Force the use of a specific Steam Play compatibility tool* **off** – the
   AppImage is a Linux program and must not run through Proton.

Tips:

- The in-game menu opens with **Select + Start** on the gamepad, so Steam Big Picture and the Steam Deck need
  no keyboard. If Steam Input remaps the gamepad, set the entry's controller layout to *Gamepad*.
- Translate the games once in the library (*Main menu → Translate all games*) before adding them, so they
  start native right away.
- Box art: Steam's *Manage → Set custom artwork* or tools such as SteamGridDB take any picture.

## Files and folders

| What | Linux | Windows (inside the launcher folder) |
|---|---|---|
| Settings (`launcher.ini`, per game `games/<set>.ini`) | `~/.config/neogeo-launcher` | `user\config\neogeo-launcher` |
| Save states, memory cards, arcade backup data (`mvs/`) | `~/.local/share/neogeo-launcher` | `user\data\neogeo-launcher` |
| Translated games, `launcher.log` | `~/.cache/neogeo-launcher` | `user\cache\neogeo-launcher` |

Deleting the cache folder only removes translations (they are made again); settings and save states stay.

**Portable AppImage:** create two folders next to the AppImage, named like the file plus `.home` and `.config`
(for example `NeoGeoLauncher-0.16-x86_64.AppImage.home` and `….AppImage.config`), or start it once with
`--appimage-portable-home` and `--appimage-portable-config`. Settings then go to the `.config` folder, save
states, memory cards and translated games to the `.home` folder. This does not apply if your system sets
`XDG_DATA_HOME` or `XDG_CACHE_HOME` itself.

## Where is …?

| I want to … | Go to |
|---|---|
| add a ROM folder | *Start → Settings → Add folder* |
| play a cartridge as arcade version | *Settings → Cartridge system* (all games) or *Game options → Game settings → System* |
| play with coins and credits | *Settings → Free play (arcade) → Off* |
| change difficulty, lives, blood … | *Game options → Game settings*, or in game *Game settings* |
| change language / censorship | *Game settings → Region* (or *Settings → Default region*) |
| switch the CRT shader | in game: *Display → Shader / Preset* |
| remove tearing | in game: *Display → Frame rate → 60 Hz (vsync)* |
| assign keys or buttons | *Settings → Controls*, or in game *Controls* |
| translate everything in advance | *Start → Translate all games* |
| see why a translation failed | *Game options → Info → Error* |
| start a game from Steam | [Steam and other frontends](#steam-and-other-frontends) |
