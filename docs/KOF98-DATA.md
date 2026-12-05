# The King of Fighters '98: character data

What KOF Studio's Characters tab reads, found by tracing the game (`kof-studio --script ... --trace`) and
reading the code that uses each table (`kof-studio --disasm`). Addresses are for `kof98h`; the studio finds the
tables in either set through the lookup routine's code, so nothing below has to be hard-coded per version.
No data from the ROM is reproduced here: only where it is and how it is laid out.

P-ROM layout: `$000000-$0FFFFF` fixed (the 68000 sees it at `$000000`), then four 1 MB banks at `$100000`,
`$200000`, `$300000`, `$400000`, shown one at a time in the window `$200000-$2FFFFF`. The game selects bank n by
writing n to `$2FFFFE`. "Bank n, window address w" is P-ROM offset `$100000 * (n + 1) + (w - $200000)`.

## Player objects

Work RAM: player 1 at `$108100`, player 2 at `$108300` (A4 in the object code).

| Offset | Size | Meaning |
|---|---|---|
| `+$00` | long | the current state routine (standing `$013AC8`; Kyo's 108 Shiki Yami Barai `$03C99C`) |
| `+$28` | long | the current graphic entry (bank 1 window address) |
| `+$3C` | long | the character's sprite map table (bank 1) |
| `+$70` | word | character number (Kyo 0) |
| `+$72` | word | animation number (Kyo standing 0, 108 Shiki Yami Barai `$9C`) |
| `+$74` | word | offset of the current step in the animation script |
| `+$7A` | byte | frames left on the current step |
| `+$7C`, `+$7D`, `+$7E` | bytes | state bytes from the script step (bit 7 of `+$7C`: the animation ended) |
| `+$90` | 4 × 5 bytes | the four boxes: type, x, y, half width, half height |

## Animations

`$005BA6` starts or advances an animation, and `$005DA2` finds the script:

1. remap: `$0B9536` holds a long per character, pointing at a table of words. Animation `a`'s script index is
   word `a`. The table ends where the next character's starts.
2. scripts: bank 2, long at `$200002 + c*4` -> a table of longs; long `index` is the script (bank 2).
3. graphics: bank 1, long at `$200002 + c*4` -> 6-byte entries: x offset, y offset (signed words: the frame's
   top left relative to the character's feet), frame number (low 10 bits).
4. sprite maps: bank 1, long at `$240000 + c*4` -> a long per frame number -> the frame's sprite map.

Bank 1 starts with a word and the graphics pointers: there are 41 characters (`$00`-`$28`).

### Script steps (6 bytes)

| Byte 0 | Meaning | Rest |
|---|---|---|
| `$00-$7F` | show a graphic for byte 0 + 1 frames | byte 1 -> `+$7E`, word 2 = graphic index, bytes 4-5 -> `+$7C`/`+$7D` |
| `$FF` | loop: back to the first step | |
| `$FE` | end: hold the last graphic, flag the end | |
| `$FD` | box | byte 1: slot (low 2 bits: 0 attack, 1-3 body) and type (upper 6 bits); then x, y (signed), half width, half height |
| `$FC` | sound | word 2 = sound request (`$007A98`) |
| `$FB` | move | word 2 = pixels along X (towards the back when positive; mirrored with the facing) |
| `$FA` | spawn an object | byte 1 = object, words 2 and 4 = x, y |

The art faces left: forward is negative X. A box's x, y is its centre relative to the feet.

### Sprite maps

`$0060E0` draws an object from its map: byte 0 palette, byte 1 format (11 formats, jump table at `$0063A8`),
byte 2 columns, byte 3 rows, then per format. Formats 0 and 1 (most frames) are a long first tile, then a row
mask per column (16 bits in format 0, 8 bits in format 1, bit 7/15 = top row); the tiles are consecutive
through the set bits, column by column. The other formats are not decoded yet.

## Not decoded yet

- special move commands (the input sequences) and how a state routine is chosen
- damage, hit stun and guard properties (box types are the likely key)
- sprite map formats 2-10, the sound request table, the object table, character palettes in the P-ROM
