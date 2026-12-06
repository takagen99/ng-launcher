# The King of Fighters '94: widescreen notes

Work in progress, following what was done for KOF98 (src/games/kof98.c, docs/KOF98-DATA.md). Set: MAME `kof94`
(NGH 055): a 2 MB program (no bank switching), 16 MB of sprites, unencrypted. Nothing from the ROM is
reproduced here, only where things are.

## Status

- `src/games/kof94.c` widens KOF94 with the normal Widescreen setting (launcher Game Settings, `--widescreen`).
  Done: the stage layers in fights (step 2 below). Still to do, step by step: the other screens (title, team
  select, story, endings) and the text rows; `--wide-experimental` is no longer needed.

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

## Step 2: wider stage layers (src/games/kof94.c, opt-in with --wide-experimental)

The stages are 768 pixels wide, like KOF98's (checked by forcing the fighters to both ends, and against the
fightersgeneration.com stage rips, all 768 wide). The camera word `$10904C` runs from `$5008` (`$100`) to
`$4FFC` (`$2D0`), both set for every stage at `$035B3A`; the parallax layers' limits (`$5000-$5010`) follow from
them. Tiles are streamed one 16-pixel column at a time:

| Address | What |
|---|---|
| `$0018B0` | the column entering on the right: ring index +20 (`$1908`), map X +320 (`$199A`), loader `$1B4E` (20 rows) |
| `$0018C6` | the column entering on the left: index -2, map X -32 |
| `$001908`, `$001956` | the ring slot of a column; both also set `+$6C` (first column = scroll/16 - 2, or -1 when moving right) |
| `$001B9C` | vertical streaming: one row across 24 columns |
| `$00244C` | the stage-start fill: four 16x16-tile map chunks, the whole 32-column ring |
| `$001C7E` | the layer drawing; the column X follows from `+$6C` |

The patch (L = margin in columns, 4 at 424 pixels):
- layers of n columns get n + 2L where that is 23-31 (no layer has such a count; this is how the routines
  recognise a widened, unzoomed layer),
- `+$6C` L columns lower at `$21AA`, `$1948` and `$198C` (the ends of `$1908`/`$1956`),
- the streaming L columns further out on both sides,
- one column of the window re-streamed per frame from `$1C7E` (counter: the layer object's unused byte `+$FF`),
  because the stage-start fill and the vertical streaming do not cover the extra columns,
- the camera's left limit `$100 + margin + 8` (the stage's left end lies 8 pixels inside the original picture);
  the right limit already shows art to the edge.

Result: all nine stages show art across the 424-pixel picture at both ends and in between. Left: a thin dark
strip at the top-left of the Korea and Italy far layers at the left end; 480 pixels (L would be 5) keeps 16
black pixels each side.

## Then

1. The other screens (team select, story, endings), the text rows (credits), shadows (flicker palette), sound
   driver commands for MP3 music.
2. The Korea/Italy far layers at the left end.
