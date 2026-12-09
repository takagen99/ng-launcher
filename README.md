# Neo Geo Launcher

Play Neo Geo games – Neo Geo CD discs and AES/MVS cartridges – on Linux and Windows as **native code**. The
launcher translates each game's 68000 program into C once, compiles it and from then on runs it directly on
your CPU (static recompilation). Around that it offers a gamepad-driven library, CRT shaders, save states and
remappable controls.

**No game data is included.** There is no game code, no BIOS and nothing derived from ROMs in this project.
Programs, graphics and sound are read at run time from your own disc images and cartridge sets, and
everything generated from them (translated code, caches) stays on your computer.

![Library](docs/screenshots/library.png)

**[Manual](docs/MANUAL.md)** – menus and where each option is, controls, command line, adding games to Steam.

## Supported systems

| System | Games | How they play |
|---|---|---|
| **AES** – home console | cartridge sets (ZIP or .neo) | home mode, the default for cartridges: options menus, no coins |
| **MVS** – arcade board | the same cartridge sets | arcade mode: coins and credits (or free play), attract mode, title countdown, high scores kept |
| **Neo Geo CD** | disc images (CHD, CUE/BIN) | with the CD system's loading, CD audio and memory card |

AES or MVS is chosen globally or per game (see [Home and arcade mode](#home-and-arcade-mode)).

## Features

- **Native game code** – each game is translated once in the background and then runs as compiled code; no
  BIOS file needed
- **Neo Geo CD and cartridges** – CHD/CUE disc images, MAME/FBNeo ZIP sets and `.neo` files
- **Library** – gamepad-driven, with filters (favourites, recently played, CD, AES/MVS), play time per game
- **CRT shaders** – RetroArch slang presets through librashader, crt-guest-advanced, crt-royale and
  crt-aperture bundled, your own presets possible; globally or per game
- **Save states** – 10 slots per game
- **Frame rate** – the console's original 59.60 Hz for VRR screens (FreeSync/G-Sync), or 60 Hz with vsync
  for tear-free play on any monitor
- **Controls** – global or per-game key and gamepad bindings, including A+B+C+D on a single input
- **Picture sizing** – 304- or 320-pixel picture width before shaders and an integer scale limit in fullscreen
- **Home or arcade mode** – cartridges run as on the AES home console or as on an MVS arcade board (coins,
  credits, attract mode, title screen, high scores kept); globally or per game
- **Per-game settings** – region (Japan/USA/Europe), system and the game's own soft DIP switches

![In-game menu](docs/screenshots/ingame-menu.png)
![Display settings](docs/screenshots/display-menu.png)

## Installation

Download the latest version from the [releases](../../releases). On first start, add your ROM folders in the
library's settings (*Start → Settings → Add folder*). The browser starts next to the launcher. On Windows,
use its drive list to browse another drive.

### Windows

Windows 10 or 11, 64-bit, with a graphics driver for OpenGL 3.3.

1. Unpack `NeoGeoLauncher-<version>-windows-x64.zip` to a folder of your choice, e.g. `C:\Games\NeoGeoLauncher`.
2. Start `neogeo-launcher.exe`. Windows SmartScreen may warn about an unknown publisher: choose *More info →
   Run anyway*.

Nothing else is needed: Python and the C compiler for the translation come with the package. The launcher
installs nothing and writes only into its own folder – settings, save states and translated games are kept
in `user\`. To remove it, delete the folder.

**Updating:** use *Main menu → Updates*, or unpack the new version over the old one. The `user\` folder
with your settings, save states and translated games is kept, and the new version takes it over. If games
should still not show as *native* afterwards, delete `user\cache` – settings and save states stay, the
translations are made again the next time you play.

### Linux

64-bit x86 Linux (glibc 2.34 or newer) with OpenGL 3.3.

1. Make the AppImage executable: `chmod +x NeoGeoLauncher-<version>-x86_64.AppImage`
2. Start it.

The translation uses the system's Python 3 and C compiler. Install them once (`ccache` is optional and speeds
up translating a game again):

| Distribution | Translation tools | FUSE, only if the AppImage does not start |
|---|---|---|
| Fedora | `sudo dnf install python3 gcc` | `sudo dnf install fuse-libs` |
| Debian / Ubuntu | `sudo apt install python3 gcc libc6-dev` | `sudo apt install libfuse2` (Ubuntu 24.04: `libfuse2t64`) |
| Arch | `sudo pacman -S --needed python gcc` | `sudo pacman -S --needed fuse2` |

Settings are kept in `~/.config/neogeo-launcher`, save states in `~/.local/share/neogeo-launcher`, translated
games in `~/.cache/neogeo-launcher`.

**Updating:** use *Main menu → Updates*, or replace the AppImage with the new one. Settings, save states and translations are kept. If games
should still not show as *native* afterwards, delete `~/.cache/neogeo-launcher` – the translations are made
again the next time you play.

## How a game becomes native

Every game is translated **once**; nothing has to be done by hand:

1. **First start:** the game plays right away in the built-in interpreter. At the same time the translation
   starts in the background; it takes about a minute on Windows and a few minutes on Linux.
2. **Every later start:** the game runs as native code. The library shows its status: *native*,
   *translating* or *interpreter*.
3. **While you play:** if the game reaches code the translation did not know yet (for example a routine first
   used in a later level), that part runs in the interpreter for the moment; the launcher remembers it and
   adds it to the translation after the session.

*Translate all games* in the main menu translates the whole library in advance, one game after the other.
A game's options offer *Retranslate* and *Play in interpreter*. If a translation fails, the game is marked
*failed* and its options show why; it keeps playing in the interpreter (see [Known issues](#known-issues)).

## Home and arcade mode

Cartridge games start in **home mode** by default, as on the AES console. In **arcade mode** they behave as on
an MVS arcade board: the attract mode says *insert coin*, a coin brings up the title screen with its
countdown, and continues cost credits. Some games differ between the two (difficulty, texts, endings,
explanation screens). Choose the mode under *Settings → Cartridge system*, or per game under *Game settings →
System*.

For Kizuna Encounter, the library identifies the ROM by its contents and offers both the standard game and
the four-player arcade version from the same ZIP or .neo file.

- **Free play** is on by default: *Start* begins a game without coins. Switch it off under *Settings → Free play
  (arcade)* to play with credits.
- **Coins:** each player's *Coin* button (keyboard 5 and 6 by default, assignable under *Controls*). In arcade
  mode *Select* inserts a coin as well, because an MVS has no select buttons. Coin slot 1 gives one credit per
  coin, slot 2 two, as on a factory-new MVS.
- **High scores and game data** that the game keeps in the board's backup memory are saved per game, next to
  the memory card files.
- The arcade mode runs at the MVS frame rate of 59.19 Hz (home mode: 59.60 Hz).
- Not reproduced: the MVS BIOS menus (test mode, coin settings, clock) and its own *how to play* screen; games
  that draw their own explanation screens show them.
- With a BIOS file (see below) the BIOS's logo also comes between the demos, followed in the US region by the
  "Winners don't use drugs" screen and in the Japan region by its warning.

For menu details, the command line and Steam see the **[manual](docs/MANUAL.md)**.

## Your own shader presets

Set a folder under *Settings → My presets folder*; its presets then appear as *My presets* under *Display →
Preset* in the in-game menu.

- Only RetroArch's **slang** presets (`.slangp`, RetroArch's `shaders_slang` folder) work. The `.glslp` and
  `.cgp` presets of RetroArch's OpenGL driver do not.
- The launcher draws with OpenGL 3.3 on Linux and Windows. librashader translates the slang presets for it, so
  presets RetroArch runs with Vulkan work here too, and no Vulkan driver is needed.
- Presets find their shader files through relative paths. Choose the whole folder (for example RetroArch's
  `shaders_slang` or a copy of [libretro/slang-shaders](https://github.com/libretro/slang-shaders)), not single
  `.slangp` files copied elsewhere.
- Shaders are compiled each time a preset loads (there is no shader cache), so large presets can take a moment.
  A preset that does not compile shows its error in the menu.

## Known issues

- **Windows: very deep launcher folders.** Translated games keep their files about 75 characters below the
  launcher folder, and the bundled C compiler cannot use paths longer than 260 characters. A launcher folder
  path longer than about 185 characters therefore makes translations fail. Use a short folder such as
  `C:\Games\NeoGeoLauncher`.
- **Windows: virus scanners.** A scanner may remove or block the game library that a translation builds on your
  computer. The game then plays in the interpreter and is marked *failed*. Allow the launcher's folder in the
  scanner and choose *Translate again*.
- **Windows has had less testing than Linux.** This applies above all to graphics drivers, shaders, gamepads
  and sound. Please report any problems you find.
- **Arcade sticks and other controllers that SDL does not recognise** may not be detected as gamepads.
- **macOS** builds from source (a contribution, tested by its author on an Intel Mac). There is no macOS
  package and we do not test it ourselves.
- **Not supported:** Windows on ARM, 32-bit systems and Android.

### Reporting a problem

Please open an issue and include:

- your system (Windows or Linux) and the launcher version (shown in the library's title line)
- the game, and its status and *Error* line from the game's options
- `launcher.log` from the cache folder. On Windows that is `user\cache\neogeo-launcher`, on Linux
  `~/.cache/neogeo-launcher`.
- if a translation failed, the game's `recomp\<id>\recomp.log` from the same folder
- on Windows, the launcher folder's full path (you may replace your user name)

## Interpreter, static recompilation and emulators

All three run the same game program written for the Neo Geo's 68000 CPU; they differ in when and how that
program is turned into something your computer can execute:

- **Emulator.** An emulator imitates the whole console while you play. Its CPU core reads the game's machine
  code one instruction at a time, works out what the instruction means and carries it out – again and again,
  millions of times per second, for as long as you play.
- **Interpreter (in this launcher).** The built-in interpreter works the same way as an emulator's CPU core.
  The launcher uses it only as a stand-in: until a game is translated, for code the translation does not
  cover yet, and as the reference the translation is checked against.
- **Static recompilation (this launcher).** The game program is translated *before* it runs: once, ahead of
  time, into C, which a C compiler turns into a native library for your CPU. When you play, there is no
  reading and decoding of 68000 instructions any more – the game is ordinary compiled code. The translation
  behaves exactly like the interpreter, down to every frame.

What the launcher still reproduces in software is the hardware the game program talks to: the video chip
with its sprites, the YM2610 sound chip, the Z80 running the game's own sound program, and CD audio. The
console's system functions (loading, CD audio, memory card, settings) are built in, so no BIOS file is
needed.
Optional: with a Neo Geo BIOS file (in the game's ZIP, `neogeo.zip`/`aes.zip` next to the games, or loose in
the ROM folder), cartridge games whose logo is drawn by the BIOS show it. No BIOS code runs; see the
[manual](docs/MANUAL.md#bios-file-optional).
Neo Geo CD games also look for optional BIOS data beside their disc images.

## Accuracy

The aim is the behaviour of the real hardware. Translated code is checked frame by frame against the
interpreter.

- **CPU speed.** The 68000 runs at its 12 MHz with the exact cycle count of every instruction and of
  interrupt acceptance. Wait states on the cartridge bus are set per game as in the MiSTer core's list (The
  King of Fighters '94 has one on every program ROM access, for example; most games have none). Slowdowns a
  game has on the console (Metal Slug X in busy scenes, for example) therefore appear here too.
- **Video timing.** Sprites, the raster interrupt and the line counter follow the video chip's timing within
  each line, checked against a simulation of the chip (the MiSTer core by Furrtek, `tools/lspc_sim`).
- **"Random" demos.** Many games draw their attract-mode choices (teams, stages, CPU moves) from values that
  depend on that exact timing, such as the current picture line. Their demos can pick differently from a
  real console or an emulator; the game itself is not affected.

## License

The launcher's own code is released under the MIT License (`LICENSE`). Neo Geo is a trademark of SNK; this
project is not affiliated with or endorsed by SNK.

Third-party components keep their own licences:

- [neogeorecomp](https://github.com/sp00nznet/neogeorecomp) (68k → C translator, adapted) – MIT
- [Musashi](https://github.com/kstenerud/Musashi) (68000 interpreter) – MIT
- [chips](https://github.com/floooh/chips) (Z80) – zlib
- [ymfm](https://github.com/aaronsgiles/ymfm) (YM2610) – BSD-3-Clause
- [libchdr](https://github.com/rtissera/libchdr) (CHD reader) – BSD-3-Clause
- [miniz](https://github.com/richgel999/miniz) (ZIP reader, shipped with libchdr) – MIT
- [Dear ImGui](https://github.com/ocornut/imgui) – MIT
- [librashader](https://github.com/SnowflakePowered/librashader) (loaded at run time) – MPL-2.0
- [SDL](https://github.com/libsdl-org/SDL) (window, input, sound) – zlib
- [Press Start 2P](https://github.com/google/fonts/tree/main/ofl/pressstart2p) (menu font) – SIL OFL 1.1
- MAME (cartridge protection algorithms, load layouts, game metadata) – BSD-3-Clause
- Shader presets and passes from [libretro/slang-shaders](https://github.com/libretro/slang-shaders) and
  others – separate files under their authors' licences, listed in `third_party/shaders/LICENSES.md`
- Windows package only: [Python](https://www.python.org) embeddable package – PSF License;
  [TinyCC](https://repo.or.cz/tinycc.git) – LGPL-2.1 (all licence texts in the package's `licenses\` folder)

<br>

<p align="center">
  <a href="https://www.buymeacoffee.com/vornoff"><img src="https://img.buymeacoffee.com/button-api/?text=Buy%20me%20a%20coffee&amp;emoji=%E2%98%95&amp;slug=vornoff&amp;button_colour=BD5FFF&amp;font_colour=ffffff&amp;font_family=Lato&amp;outline_colour=000000&amp;coffee_colour=FFDD00" alt="Buy me a coffee"></a>
</p>
