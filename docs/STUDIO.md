# KOF Studio

An asset browser and editor for Neo Geo cartridge sets, built on the Neo Geo Launcher's core. It is made
for The King of Fighters '98 (`kof98h`, `kof98`) first, but everything in it works on any cartridge set the
launcher loads.

**No game data is included or stored.** The studio reads your own ZIP set. Edits are saved as a *mod*: only
the bytes you changed, applied on top of your set when the launcher starts.

## Running

From the launcher: a game's options (in the library) have **Open in KOF Studio**. Or directly:

```
kof-studio.exe <set.zip>
```

Without an argument, a file dialog asks for the set. The studio runs the game in the interpreter only, so
every edit takes effect immediately and every memory access can be watched.

| Tab | What it does |
|---|---|
| **Game** | Play with the launcher's controls (default P1: arrows, A S D F, Return start; P2: I K J L, 7 8 9 0, 2 start; gamepads too), pause, step one frame, speed, quick save/load state. The input history shows P1's inputs in numpad notation (2 down, 6 forward, 5 neutral) with how many frames each was held. |
| **Characters** (KOF98) | Every character's animations as the game's scripts define them: frame timing, the graphic of each step, hitboxes (red attack, blue body), sounds, movement and spawned objects, with a playable preview. Every field is editable and lands in the mod. **Show player 1's current animation** jumps to whatever P1 is doing in the paused Game tab. Name the characters as you identify them (character 00 is Kyo). Details: [KOF98-DATA.md](KOF98-DATA.md). |
| **Sprites → Live sprites** | Pause on a frame and capture: every object the game drew (a sprite chain) is listed and drawn with its own palette. Export a frame as PNG. Click a tile to paint it. |
| **Sprites → Tile browser** | All C-ROM tiles, 256 per page, in any palette. Click a tile to edit it: left click paints, right click picks a colour, plus flip, clear and revert. |
| **Palettes** | The palette RAM as the game set it. Edit colours live; **Find in P-ROM** locates the palette in the program ROM, and **Write to P-ROM** makes the edit part of the mod. Most palettes, including the fighters', come straight from the P-ROM. |
| **Sounds** | Scans all 256 sound-driver commands. Each is played by the game's own Z80 driver, measured and classified as music (still playing at the end), a sound effect or silent. Play, label, export WAV. |
| **Samples** | The ADPCM sample table the scan recorded: which V-ROM samples each command starts. Play, export WAV, **replace with your own WAV** (re-encoded to ADPCM-A, cut or padded to the slot), revert. |
| **Mod** | Changed bytes per ROM region, save or load a `.kofmod`, revert everything, and **Test in the launcher**. |

Per-game files (sound index, states) are kept in `user/studio/<set>/` next to the executable.

### Command line

```
kof-studio.exe kof98h.zip --scan-sounds 12          # scan all codes, 12 s each
kof-studio.exe kof98h.zip --list-sounds             # print the index
kof-studio.exe kof98h.zip --export-sound 21:60:C:/out/intro.wav
kof-studio.exe kof98h.zip --export-sample 120:C:/out/s120.wav
kof-studio.exe kof98h.zip --export-tiles 8000:512:C:/out/tiles.png
kof-studio.exe kof98h.zip --shot 900:C:/out/frame.png
kof-studio.exe kof98h.zip --script tests/start_fight.txt --run 4250 --tab Sprites
```

`--script` reads kof98recomp's input format (`FRAME[-END] key+key`, keys `start a b c d up down left right`,
`p2` prefix for player 2).

Investigation tools (how the KOF98 tables were found):

```
kof-studio.exe kof98h.zip --script tests/studio/kyo_moves.txt --trace C:/out/kyo:4150:5520   # RAM, VRAM, ROM reads per frame
kof-studio.exe kof98h.zip --disasm 5da2:40                                                    # 68000 disassembly
kof-studio.exe kof98h.zip --script tests/studio/kyo_moves.txt --shot 4190:C:/out/x.png --k98 0:9c:C:/out/fireball.png
```

### Widescreen

KOF98 (`kof98h` and `kof98`) plays in widescreen, ported from kof98recomp: the stages are drawn across the
width, the camera and the stage corners are moved in to match, and the 320-pixel menus continue into the
margins (copies of their own columns, or kof98recomp's painted stone art in `assets/kof98`). In the launcher:
*Game settings → Widescreen* (off, 400, 16:9 = 424, 480; default 16:9), or `--widescreen`, `--width N`, `--4x3`.
In the studio: the *widescreen* box on the Game tab. Widescreen patches the program, so it plays in the
interpreter.

Beyond kof98recomp: in fights, a far background layer whose art ends before the edge of the wide picture at a
stage end (Korea's sky and buildings) is continued with its own mirrored edge columns, inside the margin only;
the messages beside the fighters (fix layer rows 9-22: "RUSH n HITS" with its sprite digits, "COUNTER",
"YOU LOST. ADVANTAGE GIVEN. GOOD LUCK!") move out to the edge of their side, and the credits (row 29) do on
every screen, as long as the middle of the row is empty. The small "WINNER" tag that the game parks above the
screen with 16 lines still showing (hidden by a CRT's overscan) is not drawn while it is parked.

**Your own margin art.** Every 320-pixel background that is mirrored into the margins can have painted margins
instead: in the studio, pause on the screen with widescreen on and press *Margin art template* (or
`kof-studio --widescreen --script ... --shot F:x.png --art-template DIR`). It writes `bg_<first tile>.png`:
480 x 224, indexed in the background's 16 colours (index 0, shown magenta, is "nothing"), the game's picture
at X 80-399 and the current mirrored margins as a start. Paint the margins with those 16 colours (an indexed
mode keeps them; extra colours become the nearest), then copy the file into `assets/kof98/`. The win screen's
"WINNER" stone is `bg_08DD0.png`.

**China stage.** The boat's swell is a sine wave the game reads from the system ROM's table at $C04000. The
launcher answered word reads of that area with $FFFF for cartridges, so the boat jumped between two heights
every two seconds (in 4:3 as well); word reads now get the table, and the swell is smooth.

**Objects in the margins.** The game's sprite composer ($0060E0) dropped every object whose screen X was
past 320 or left of 0, so team mates standing in the background, projectiles and effects vanished in the
margins or popped in and out at the old edge. Widescreen replaces that test with a call to a small routine in
the P-ROM's unused space that tests against the wide picture. (A team mate who stands further out than the
margin, like player 1's second member at the start of a round, still walks in as the camera moves; the 480
setting shows more.)

### Flicker effects and shadows

The game shows the fighters' shadows (and some projectiles and effects) only every other frame, which a CRT
blurred into transparency. With *Flicker effects: Transparent* (launcher picture settings, on by default; the
*transparency* box in the studio) a pixel that alternates between two objects frame by frame is shown as their
mix, and shadow pixels (KOF98: palette $FE) as a dark tint, *Shadow darkness* 25-100 %. It works in 4:3 too
and with translated code.

### Win portraits

`kof-studio kof98h.zip --extract-portraits tests/studio/teamvs_win.txt:C:/out:0-28` wins a scripted Team VS
match with player 1's team set to each character in turn and saves the win screen's portrait as
`portrait_<character>_<first tile>.png` (RGBA, transparent background, the game's resolution).

**HD win portraits.** Put a PNG (any size, with transparency, framed like the game's portrait) at
`assets/kof98/hd/portrait_<character>.png`, e.g. `portrait_00.png` for Kyo; the numbers are those of the
extracted portraits. On the win screen the game's portrait is left out and the frame is composed four times
larger with the HD picture, under the quote box and anything else above it. The launcher shows it in the window,
the studio in the Game tab and in `--shot` images. Portraits are recognised by their first tile
(`src/kof98_portraits.inc`, made from the extraction).

### Music replacement (MP3)

In the studio's Sounds tab, select a music code and press **Replace with MP3...**: the file is copied to
`music/<game>/<code>.mp3` next to the programs (`music/kof98` for every KOF98 set), and from then on, in the
studio and the launcher, the game's request for that track plays the MP3 instead (looping). The sound driver
gets KOF98's stop-music command ($20) in its place, so the original stops and sound effects go on; any other
track, a stop or a reset ends the MP3, and the game's fades ($05, $0A) fade it. **Remove MP3** brings the
original back. Codes marked MP3 in the list are replaced. MP3 decoding: dr_mp3 (public domain / MIT-0).

### Playing a mod

```
neogeo-launcher.exe kof98h.zip --mod my-mod.kofmod
```

When a mod changes the P-ROM, the launcher plays in the interpreter: the cached native translation was made
from the unedited program.

## Mod file format

Little endian: `"KOFMOD1\0"`, u32 length + set name, u32 run count, then per run: u8 region (0 P-ROM,
1 C-ROM, 2 V-ROM, 3 M1, 4 S-ROM), u32 offset, u32 length, the bytes. Offsets are into the regions as the
launcher holds them: P-ROM in 68000 byte order after decryption, C-ROM with each pair byte-interleaved.

## Building on Windows

With MSYS2 (UCRT64: `gcc cmake ninja SDL2 pkgconf`):

```
tools/msys2/build.sh <source dir>       # launcher + studio into dist/NeoGeoLauncher
tools/msys2/build_tcc.sh <deps dir>     # TinyCC for the launcher's translations (once)
tools/msys2/package.sh <source dir>     # the full portable folder
```

## Not done yet

- **Character data**: special move commands (inputs), damage tables, the rarer sprite map formats, names.
- **Voices**: the scan finds the music and system sound effects, but most character voices are started
  another way and are not in the sample table yet.
- **Music replacement** with your own audio files while the game plays.
- Unlocking the hidden characters.
