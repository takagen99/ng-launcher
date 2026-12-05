# The King of Fighters '94: widescreen notes

Work in progress, following what was done for KOF98 (src/games/kof98.c, docs/KOF98-DATA.md). Set: MAME `kof94`
(NGH 055): a 2 MB program (no bank switching), 16 MB of sprites, unencrypted. Nothing from the ROM is
reproduced here, only where things are.

## Status

- `src/games/kof94.c`: the module exists, without patches: KOF94 plays in 4:3. `--wide-experimental` (launcher
  and studio) widens it unpatched, to see what the game draws in the margins on its own.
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

## Next (step 2)

1. Find the layer routine that fills the SCB4 shadow (`$10947E`): watch RAM writes into it (a RAM write watch
   for the studio is the first tool to add), then read the routine: its column count (22), the 352-pixel
   window, the visibility test, and where its sprite slots come from.
2. The camera limits per stage and the wall positions (the 9 stage setups).
3. The other screens (team select, story, endings), text rows, shadows (flicker palette), sound driver
   commands for MP3 music.
