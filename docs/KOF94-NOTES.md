# The King of Fighters '94: widescreen notes

Work in progress, following what was done for KOF98 (src/games/kof98.c, docs/KOF98-DATA.md). Set: MAME `kof94`
(NGH 055): a 2 MB program (no bank switching), 16 MB of sprites, unencrypted. Nothing from the ROM is
reproduced here, only where things are.

## Status

- `src/games/kof94.c`: the module exists, without finished patches: KOF94 plays in 4:3. `--wide-experimental`
  (launcher and studio) widens it unpatched, to see what the game draws in the margins on its own; with
  `NGL_KOF94_COLS=N` as well, the stage layers get N columns (investigation, below).
- Unpatched, every stage is drawn only over the original window and the margins stay black; team mates
  standing in the background do appear in the margins (KOF94 does not seem to cull objects at the edge the way
  KOF98's sprite composer does).

## Getting around

- `tests/studio/kof94_fight.txt`: title (start at 1900), Team Play, How to Play, the default team (Italy:
  Terry, Andy, Joe) and order; the first fight starts at about frame 3200.
- The attract sequence: story text 300-900, team intro ~1200, title ~1800, team select demo ~2100, a demo
  fight on the USA stage 2700-3600, rankings.
- Forcing a stage: poke the opponent team, `2500-3150 poke 1087DE=0N` and `2500-3150 poke 1087E0=0N`:
  0 Brazil, 1 China, 2 Japan, 3 USA, 4 Korea, 5 Italy, 6 Mexico, 7 England, 8 Rugal's ship.
- Winning quickly: player 2's life is the word at `$108420` (struct + `$120`): `poke 108420=00`,
  `poke 108421=00` and attack; the ladder then goes USA, Korea, China, Mexico...

## RAM (work RAM at $100000; A5 = $108000 as in KOF98)

| Address | Meaning |
|---|---|
| `$108100` | player 1 object, the same layout as KOF98: `+$00` state routine, `+$18` X, `+$28` animation pointer, `+$70` character, `+$72` animation |
| `$108300` | player 2 object |
| struct `+$120` | life (word; Terry and Brian start at 195), `+$122` the bar as drawn (drains after a hit) |
| `$1087DE`, `$1087E0` | the opponent team, which picks the stage (see above); a copy at player 2 `+$131` |
| `$10904C` | camera X (also at `$109094`, `$1090F4`); `$109054` and `$109194` move faster/slower: parallax layers |
| `$10947E` | the SCB4 (sprite X) shadow buffer, copied to VRAM in vertical blank by the unrolled loop at `$033B3C` |

## Stage layers: the main difference from KOF98

KOF98 draws each stage layer as a ring of 32 sprite columns (512 pixels) and hides the columns outside the
view, so widescreen there is mostly constants (kof98recomp's 52 patches). KOF94 gives a layer 22 columns,
not 32: on the USA stage, slots 18-32 and 1-7 (slots 8-17 hold other things), 512 pixels tall (32 tiles), a
ring covering 352 pixels (hardware X -19..333), the same 352-pixel window as KOF98's. Widening KOF94 therefore
needs more sprite columns per layer (a different slot allocation), not only wider constants.

## Step 2 so far: the stage layer routine

Found with the RAM write watch (`kof-studio --watch-writes LO-HI:FROM-TO:file`) on the SCB4 shadow:

- The shadow buffer at `$10947E` starts with a VRAM address (`$8461`: the double buffer alternates the sprite
  slots each frame) followed by the X of consecutive slots.
- `$001C90` draws one layer object (A4) into the shadow buffers: `+$60` (byte) is the number of columns, `+$6A`
  the first sprite slot, `+$78` the scroll position, `+$7C` Y, `+$A0` a table of per-column offsets. Slot and
  buffer indices wrap at `& $3F` (bytes), a ring of 32 columns, so a layer can have up to 32.
- The column count is set by `move.b #imm,($60,A4)` (`19 7C 00 nn 00 60`) in each layer's setup: 44 places,
  30 of them 22 columns (`$16`), three 32, others 11-21. (In the MAME file `055-p1.p1` the two halves are
  swapped: file offset `$13xxxx` is 68000 address `$03xxxx`.)

Experiment (`NGL_KOF94_COLS=N` with `--wide-experimental`, in src/games/kof94.c): the 22-column layers get N.
- 28 columns: the USA and China stages fill most of the wide picture; the extra columns appear on the right
  only, so the left margin stays partly black.
- 32 columns: stray sprites (the USA stage's top), so 32 overruns something; 28 is the safe direction.

## Step 2: wider layers (src/games/kof94.c, opt-in with --wide-experimental)

- The first column moves L columns left (L covers the margin, 4 at 424 pixels) and the 22-column layers get
  22 + 2L columns: `$0021AA` (the ring slot of the first column, `+$6C`) and `$001C9E` (its X) call two small
  routines placed in unused, zero-filled P-ROM at `$0FF800`/`$0FF840` (the free run is `$0FF033-$0FFB0C`), only
  for unzoomed layers (`+$68 = $FF`).
- Result: on all nine stages the left margin now shows stage art; on several (Brazil, China, Korea, USA) the
  right margin shows leftover graphics (the SNK logo's tiles).
- Why: there is no tile streaming during a fight (no SCB1 writes after the stage starts). A layer's art is
  loaded once into its 32-column ring, and the stages are narrow: on the USA stage the main layer has 28 columns
  of art (448 pixels; ring slots 14-17 keep other graphics). The camera range in a fight is about 140 pixels
  (`$10904C` 335..475): the stages are the 320-pixel view plus the camera's travel, about 450 pixels, against
  KOF98's 768.

## The decision this leads to

A 424-pixel view on a ~450-pixel stage leaves the camera almost no travel. Options:

1. Keep the stage art faithful: narrow the camera range per stage (as for KOF98) so the view never leaves the
   art. At 424 the camera barely moves (about 24 pixels), at 400 about 48; fighters can stand further apart.
2. Keep the original camera travel and fill what lies beyond a stage's art: mirrored edge columns (as KOF98's
   Korea far layer), or painted art per stage (margin art templates extended to stage layers).
3. A narrower widescreen for KOF94 (e.g. 384) as a compromise between the two.

## Then

1. The chosen camera/stage-edge handling; the wall positions.
2. The other screens (team select, story, endings), text rows, shadows (flicker palette), sound driver
   commands for MP3 music.
