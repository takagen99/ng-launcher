# Neo Geo Launcher

Play Neo Geo games on Linux and Windows. The launcher recompiles the games' 68000 code to run natively on
your CPU.

Use your own disc images or cartridge sets. Game data and BIOS files aren't included. Translated code and
caches stay on your computer.

![Library](docs/screenshots/library.png)

[Manual](docs/MANUAL.md) · [Changelog](CHANGELOG.md)

## Supported systems

| System | Formats | Notes |
|---|---|---|
| **AES / MVS** | MAME/FBNeo ZIP sets and `.neo` files | [Home or arcade mode](#home-and-arcade-mode) |
| **Neo Geo CD** | CHD and CUE/BIN disc images | CD audio and memory card |

## Features

- Gamepad-driven library with filters and play time per game.
- Global or per-game controls, including A+B+C+D on one key or button, and 10 save slots per game.
- CRT shaders, 304- or 320-pixel picture width before shaders, and a fullscreen integer scale limit.
- Original timing for VRR displays (59.60 Hz in home mode, 59.19 Hz in arcade mode), or 60 Hz with vsync.
- Per-game region and soft DIP settings.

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

Python and the C compiler come with the package. Settings, saves and translations live in its `user\` folder.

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

### Updates

Use *Main menu → Updates*. For a manual update, replace the AppImage or unpack the new Windows ZIP over
the old one. Your settings and saves stay in place. See the [manual](docs/MANUAL.md#files-and-folders)
for storage paths.

## How a game becomes native

On first launch, you can play in the interpreter while the launcher translates the game's 68000 code to C
and compiles it. Later sessions use the compiled code. If the game reaches a routine the translator hasn't
seen, the interpreter runs it and the launcher can add it to the compiled version after you quit. The
launcher still emulates the Neo Geo video and sound chips.

To compile ahead of time, choose *Translate all games* in the main menu or *Translate now* for one game.
*Retranslate* rebuilds an existing translation, and *Play in interpreter* skips it for the current session.
If a build fails, the game still plays and *Game Options → Error* shows the compiler or linker error.

BIOS files are optional. The launcher reads data from them, such as the cartridge BIOS logo, without running
BIOS code. CD games look for these files beside the disc image.
See the [manual](docs/MANUAL.md#bios-file-optional) for filenames and search locations.

## Home and arcade mode

Cartridges default to AES home mode. For the MVS attract loop and arcade credits, choose *Settings →
Cartridge system* or set *Game Settings → System* for an individual game.

The library offers standard Kizuna Encounter and the four-player arcade version from the same ZIP or
`.neo` file.

Free play is on by default. To play with credits, turn it off under *Settings → Free play (arcade)*, then
insert a coin with *Select* on a gamepad or the configured *Coin* key (5 and 6 by default). Arcade backup
data, including high scores, is saved per game.

## Your own shader presets

CRT presets such as crt-guest-advanced, crt-royale and crt-aperture are included. To add your own, point
*Settings → My presets folder* at a full RetroArch `shaders_slang` folder so the relative paths to the shader
files still work. In a game, open *Display → Preset → My presets*. The launcher uses librashader to run
`.slangp` presets on OpenGL, including presets you may already use with RetroArch's Vulkan driver. Large
presets can take a moment to compile when selected.

## Known issues

- **Windows: long paths.** The bundled compiler can fail if the launcher path exceeds about 185 characters.
  Use a short folder such as `C:\Games\NeoGeoLauncher`.
- **Windows: virus scanners.** A scanner may block or remove a compiled game library. Check the scanner's
  history, then choose *Translate again*.
- Some arcade sticks and other controllers may need an SDL gamepad mapping.
- **macOS** builds from source. The contributor tested it on an Intel Mac.
- **Not supported:** Windows on ARM, 32-bit systems and Android.

### Reporting a problem

Please open an issue and include:

- your system (Windows or Linux) and the launcher version (shown in the library's title line)
- the game, and its status and *Error* line from the game's options
- `launcher.log` from the cache folder. On Windows that is `user\cache\neogeo-launcher`, on Linux
  `~/.cache/neogeo-launcher`.
- if a translation failed, the game's `recomp\<id>\recomp.log` from the same folder
- on Windows, the launcher folder's full path (you may replace your user name)

## Accuracy

The launcher checks recompiled code against the interpreter frame by frame. It models the 68000's
instruction timing and cartridge wait states, so slowdown on the original hardware can still occur.
Sprite and raster timing are checked against the MiSTer video-chip model.

Some games use timing to pick attract-mode scenes. Their demos can play out differently on original hardware.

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
  <a href="https://www.buymeacoffee.com/vornoff"><img src="https://img.buymeacoffee.com/button-api/?text=Buy%20me%20a%20d%C3%B6ner&amp;emoji=%F0%9F%A5%99&amp;slug=vornoff&amp;button_colour=941F29&amp;font_colour=FFF3D6&amp;font_family=Cookie&amp;outline_colour=000000&amp;coffee_colour=ffffff" alt="Buy me a döner" /></a>
</p>
