/* KOF Studio: The King of Fighters '98 character data, decoded from the program (see docs/KOF98-DATA.md).
 *
 * Nothing here is copied from the game: the tables are found in the user's P-ROM by the code that reads them,
 * and every structure is read from (and edited in) ng->prom. Offsets below are P-ROM offsets; the bank window
 * $200000-$2FFFFF shows bank n at P-ROM $100000 * (n + 1).
 *
 *   animation lookup ($5DA2 in kof98h): character c, animation a
 *     remap   = word table at [ROM_REMAP + c*4]            -> script index i = remap[a]
 *     scripts = bank 2: [$200002 + c*4] -> long table       -> script = [scripts + i*4]
 *     graphics= bank 1: [$200002 + c*4] -> 6-byte entries    (x offset, y offset, frame number)
 *     frames  = bank 1: [$240000 + c*4] -> long table       -> sprite map of a frame number
 *   script step (6 bytes): byte 0 >= 0: show graphic (word 2) for byte 0 + 1 frames, bytes 1, 4, 5 -> state
 *                          byte 0 < 0: command, see k98_op_name()
 *   sprite map: palette, format, columns, rows, then per format (0: long first tile + 16-bit row mask per
 *               column; 1: the same with 8-bit masks); tiles are consecutive through the set bits */
#include "studio.h"
#include "kof98.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t rom_remap;      /* P-ROM offset of the per-character remap table list */
static int nchars;

static inline uint16_t pw(uint32_t o) { return o + 1 < ng->prom_size ? rd16(ng->prom + o) : 0; }
static inline uint32_t pl(uint32_t o) { return o + 3 < ng->prom_size ? rd32(ng->prom + o) : 0; }
static inline uint32_t bank_off(int bank, uint32_t window) { return 0x100000u * (uint32_t)(bank + 1) + (window - 0x200000u); }

/* the lookup routine: move.w ($70,A4),D1 / move.w ($72,A4),D2 / lea $xxxxxx.l,A0 */
static const uint8_t lookup_sig[] = { 0x32, 0x2C, 0x00, 0x70, 0x34, 0x2C, 0x00, 0x72, 0x41, 0xF9 };

bool k98_open(void)
{
    rom_remap = 0; nchars = 0;
    if (ng->prom_size < 0x500000) return false;
    for (uint32_t o = 0; o + sizeof lookup_sig + 4 < 0x100000; o += 2)
        if (!memcmp(ng->prom + o, lookup_sig, sizeof lookup_sig)) { rom_remap = pl(o + sizeof lookup_sig); break; }
    if (!rom_remap || rom_remap >= 0x100000) return false;
    /* bank 1 starts with a word and the graphics table; its first entry points just past the table */
    uint32_t first = pl(bank_off(1, 0x200002));
    if (first < 0x200006 || first > 0x200400) return false;
    nchars = (int)((first - 0x200002) / 4);
    return nchars > 0;
}

int k98_char_count(void) { return nchars; }

static uint32_t remap_table(int c) { return pl(rom_remap + (uint32_t)c * 4); }

int k98_anim_count(int c)
{
    if (c < 0 || c >= nchars) return 0;
    uint32_t a = remap_table(c), b = c + 1 < nchars ? remap_table(c + 1) : 0;
    int n = b > a && b - a < 0x1000 ? (int)((b - a) / 2) : 256;
    return n > 512 ? 512 : n;
}

uint32_t k98_script(int c, int anim)
{
    if (c < 0 || c >= nchars || anim < 0 || anim >= k98_anim_count(c)) return 0;
    uint16_t idx = pw(remap_table(c) + (uint32_t)anim * 2);
    uint32_t tab = pl(bank_off(2, 0x200002) + (uint32_t)c * 4);
    if (tab < 0x200000 || tab >= 0x300000) return 0;
    uint32_t s = pl(bank_off(2, tab) + (uint32_t)idx * 4);
    return s >= 0x200000 && s < 0x300000 ? bank_off(2, s) : 0;
}

bool k98_graphic(int c, int g, K98Graphic *out)
{
    uint32_t arr = pl(bank_off(1, 0x200002) + (uint32_t)c * 4);
    if (arr < 0x200000 || arr >= 0x300000 || g < 0 || g > 0x3FF) return false;
    uint32_t o = bank_off(1, arr) + (uint32_t)g * 6;
    out->x = (int16_t)pw(o); out->y = (int16_t)pw(o + 2); out->frame = pw(o + 4) & 0x3FF; out->flags = pw(o + 4) >> 10;
    out->rom = o;
    return true;
}

int k98_steps(int c, int anim, K98Step *out, int max)
{
    uint32_t s = k98_script(c, anim);
    if (!s) return 0;
    int n = 0;
    for (; n < max; n++) {
        uint32_t o = s + (uint32_t)n * 6;
        if (o + 6 > ng->prom_size) break;
        K98Step *st = &out[n];
        memcpy(st->b, ng->prom + o, 6);
        st->rom = o;
        if (st->b[0] == 0xFF || st->b[0] == 0xFE) { n++; break; }
    }
    return n;
}

const char *k98_op_name(uint8_t b0)
{
    switch (b0) {
    case 0xFF: return "loop";
    case 0xFE: return "end";
    case 0xFD: return "box";
    case 0xFC: return "sound";
    case 0xFB: return "move x";
    case 0xFA: return "spawn";
    }
    return b0 & 0x80 ? "?" : "show";
}

/* the frame's sprite map as columns of tiles; false for map formats not decoded yet */
bool k98_frame(int c, int frame, K98Frame *out)
{
    memset(out, 0, sizeof *out);
    uint32_t tab = pl(bank_off(1, 0x240000) + (uint32_t)c * 4);
    if (tab < 0x200000 || tab >= 0x300000) return false;
    uint32_t p = pl(bank_off(1, tab) + (uint32_t)frame * 4);
    if (p < 0x200000 || p >= 0x300000) return false;
    uint32_t m = bank_off(1, p);
    const uint8_t *h = ng->prom + m;
    out->pal = h[0]; out->format = h[1]; out->cols = h[2]; out->rows = h[3]; out->rom = m;
    if (out->format > 1 || !out->cols || out->cols > K98_MAX_COLS || out->rows > 32) return false;
    uint32_t tile = rd32(h + 4);
    const uint8_t *mask = h + 8;
    for (int col = 0; col < out->cols; col++) {
        uint32_t bits = out->format == 0 ? (uint32_t)(mask[col * 2] << 8 | mask[col * 2 + 1]) << 16 : (uint32_t)mask[col] << 24;
        for (int r = 0; r < out->rows; r++)
            out->tile[col][r] = (bits & (0x80000000u >> r)) ? tile++ : 0xFFFFFFFF;
    }
    out->ok = true;
    return true;
}

/* draws a frame into an ARGB image of w x h with the character's origin at (ox, oy), mirrored when flip */
void k98_draw(const K98Frame *f, const K98Graphic *g, const uint16_t *pal, uint32_t *img, int w, int h, int ox, int oy, bool flip)
{
    if (!f->ok) return;
    uint8_t px[256];
    for (int col = 0; col < f->cols; col++)
        for (int r = 0; r < f->rows; r++) {
            if (f->tile[col][r] == 0xFFFFFFFF) continue;
            tile_decode(f->tile[col][r], px);
            for (int y = 0; y < 16; y++)
                for (int x = 0; x < 16; x++) {
                    int ci = px[y * 16 + x];
                    if (!ci) continue;
                    int dx = g->x + col * 16 + x, dy = g->y + r * 16 + y;
                    if (flip) dx = -1 - dx;
                    dx += ox; dy += oy;
                    if (dx >= 0 && dx < w && dy >= 0 && dy < h) img[dy * w + dx] = color_argb(pal[(f->pal << 4 | ci) & 0xFFF]);
                }
        }
}
