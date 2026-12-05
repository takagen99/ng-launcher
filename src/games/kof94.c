/* STUDIO: the KOF94 module (src/widescreen.c has the registry). Work in progress (docs/KOF94-NOTES.md).
 *
 * Stage layers. The layer routine at $001C90 draws a layer object (A4) as columns from a ring of 32 sprite
 * slots; +$60 is the number of columns (22 for most stage layers, set by "move.b #$16,($60,A4)" in each
 * layer's setup), +$6C the ring slot of the first column, set at $0021AA from the scroll position +$78, and the
 * first column's X is ring index * 16 + 8 - scroll ($001C9E). For a wider picture:
 *   - the 22-column layers get 22 + 2L columns (the ring holds 32),
 *   - for unzoomed layers (+$68 = $FF) the first column moves L columns left: $21AA starts the ring L columns
 *     earlier and $1C9E places the first column 16 L pixels further left (two routines in the P-ROM's unused
 *     space at the end of the first MB, reached by a jmp and a jsr).
 * L covers the margin. Not finished: the camera limits and the stage ends still assume 320 pixels, so KOF94
 * plays in 4:3 unless --wide-experimental is given. NGL_KOF94_SHIFT=L and NGL_KOF94_COLS=N override L and the
 * column count (investigation). */
#include "widescreen.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static bool kof94_match(const char *set) { return !strcasecmp(set, "kof94"); }

static void put(uint32_t a, const uint8_t *b, size_t n)
{
    memcpy(ng->prom + a, b, n);
    if (a + n <= 0x100000) memcpy(ng->ram + a, b, n);     /* the 68000's view of the first MB */
}

static const uint8_t start_orig[28] = { 0x08, 0x2C, 0x00, 0x02, 0x00, 0x6E, 0x66, 0x12, 0x30, 0x2C, 0x00, 0x78, 0xE8, 0x48,
                                        0x02, 0x40, 0x00, 0x1F, 0xD0, 0x6C, 0x00, 0x6A, 0x39, 0x40, 0x00, 0x6C, 0x4E, 0x75 };
static const uint8_t x_orig[6] = { 0xD0, 0x43, 0x06, 0x40, 0x00, 0x08 };

static bool kof94_patch(const char *set, int width)
{
    (void)set;
    if (!ngl_wide_experimental && !getenv("NGL_WIDE_EXPERIMENTAL")) return false;   /* not finished: opt in */
    int margin = (width - SCREEN_W) / 2;
    int L = (margin + 15) / 16;
    if (getenv("NGL_KOF94_SHIFT")) L = atoi(getenv("NGL_KOF94_SHIFT"));
    int cols = 22 + 2 * L;
    if (getenv("NGL_KOF94_COLS")) cols = atoi(getenv("NGL_KOF94_COLS"));
    if (L < 0 || L > 7 || cols < 22 || cols > 32) return false;
    if (memcmp(ng->prom + 0x21AA, start_orig, sizeof start_orig) || memcmp(ng->prom + 0x1C9E, x_orig, sizeof x_orig)) {
        port_log("kof94: unexpected program at the layer routine - not patched\n");
        return false;
    }
    const uint32_t t1 = 0x0FF800, t2 = 0x0FF840;                /* unused (zero) space near the end of the first MB */
    for (uint32_t a = t1; a < t2 + 0x40; a++) if (ng->prom[a]) { port_log("kof94: no free space for the layer routines\n"); return false; }

    /* the 22-column layers */
    static const uint8_t pat[6] = { 0x19, 0x7C, 0x00, 0x16, 0x00, 0x60 };
    int n = 0;
    for (uint32_t a = 0; a + 6 <= 0x100000 && a + 6 <= ng->prom_size; a += 2)
        if (!memcmp(ng->prom + a, pat, sizeof pat)) { uint8_t c = (uint8_t)cols; put(a + 3, &c, 1); n++; }

    /* $21AA: +$6C = +$6A + (((scroll >> 4) - L) & 31), the shift only for unzoomed layers */
    uint8_t r1[38] = {
        0x08, 0x2C, 0x00, 0x02, 0x00, 0x6E,        /* btst #2,($6E,A4) */
        0x66, 0x1C,                                /* bne.s done */
        0x30, 0x2C, 0x00, 0x78,                    /* move.w ($78,A4),D0 */
        0xE8, 0x48,                                /* lsr.w #4,D0 */
        0x0C, 0x2C, 0x00, 0xFF, 0x00, 0x68,        /* cmpi.b #$FF,($68,A4) */
        0x66, 0x02,                                /* bne.s keep */
        (uint8_t)(0x51 | (L & 7) << 1), 0x40,      /* subq.w #L,D0 (L 1-7; 0 = nop below) */
        0x02, 0x40, 0x00, 0x1F,                    /* keep: andi.w #$1F,D0 */
        0xD0, 0x6C, 0x00, 0x6A,                    /* add.w ($6A,A4),D0 */
        0x39, 0x40, 0x00, 0x6C,                    /* move.w D0,($6C,A4) */
        0x4E, 0x75 };                              /* done: rts */
    if (L == 0) { r1[22] = 0x4E; r1[23] = 0x71; }  /* nop */
    /* $1C9E: add.w D3,D0 / addi.w #8,D0, then 16 L to the left for unzoomed layers */
    uint8_t r2[20] = {
        0xD0, 0x43,                                /* add.w D3,D0 */
        0x06, 0x40, 0x00, 0x08,                    /* addi.w #8,D0 */
        0x0C, 0x2C, 0x00, 0xFF, 0x00, 0x68,        /* cmpi.b #$FF,($68,A4) */
        0x66, 0x04,                                /* bne.s done */
        0x04, 0x40, 0x00, (uint8_t)(16 * L),       /* subi.w #16L,D0 */
        0x4E, 0x75 };                              /* done: rts */
    put(t1, r1, sizeof r1);
    put(t2, r2, sizeof r2);
    uint8_t jmp[6] = { 0x4E, 0xF9, (uint8_t)(t1 >> 24), (uint8_t)(t1 >> 16), (uint8_t)(t1 >> 8), (uint8_t)t1 };
    uint8_t jsr[6] = { 0x4E, 0xB9, (uint8_t)(t2 >> 24), (uint8_t)(t2 >> 16), (uint8_t)(t2 >> 8), (uint8_t)t2 };
    put(0x21AA, jmp, sizeof jmp);
    put(0x1C9E, jsr, sizeof jsr);
    port_log("kof94: %d stage layers widened to %d columns, shifted %d columns left (work in progress)\n", n, cols, L);
    return n > 0;
}

const WideModule wide_kof94 = {
    .name = "kof94",
    .match = kof94_match,
    .patch = kof94_patch,
    .extend = NULL,
    .frame = NULL,
    .shadow_palette = -1,
};
