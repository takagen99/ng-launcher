/* STUDIO: the KOF94 module (src/widescreen.c has the registry). Work in progress (docs/KOF94-NOTES.md).
 *
 * Stage layers (all stages are 768 pixels wide). The layer routine at $001C7E draws a layer object (A4) as
 * columns from a ring of 32 sprite slots: +$60 is the number of columns (22 for most stage layers, set by
 * "move.b #n,($60,A4)" in each layer's setup), +$6C the ring slot of the first column (from the scroll +$78:
 * $0021AA at the start, $1908/$1956 during a fight), and the column X follows from that slot. Tiles are streamed
 * one column at a time as the camera moves ($18B0 on the right: ring index +20; $18C6 on the left: index -2).
 * For a wider picture (L = the margin in columns, at most 4):
 *   - layers get 2L more columns (where that lands in 23-31, a count no layer has, so the routines below can
 *     tell a widened layer from the others),
 *   - their first column moves L columns left (+$6C at $21AA, $1948, $198C),
 *   - the streaming loads the columns L further out on both sides,
 *   - one window column is re-streamed every frame ($1C7E), for the columns the stage-start fill and the
 *     vertical streaming leave out,
 *   - the camera's limits (and the parallax layers') move inwards by the margin on both sides,
 *   - outside fights, sprites wholly beyond the original picture (which a 4:3 screen never showed) are hidden.
 * The routines live in unused, zero-filled P-ROM near the end of the first MB. On with the Widescreen setting;
 * still to do (step by step, docs/KOF94-NOTES.md): the other screens, the text rows. NGL_KOF94_SHIFT=L, NGL_KOF94_COLS=N,
 * NGL_KOF94_CAMLEFT=hex and NGL_KOF94_NOREFRESH are for investigation. */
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
static const uint8_t draw_orig[8] = { 0x3E, 0x2C, 0x00, 0x6C, 0x9E, 0x6C, 0x00, 0x6A };
static const uint8_t camera_orig[6] = { 0x2B, 0x41, 0x50, 0x10, 0x4E, 0x75 };   /* $35BD2: move.l D1,($5010,A5) / rts */
static const uint8_t tail_orig[14] = { 0x02, 0x42, 0x00, 0x1F, 0xD4, 0x6C, 0x00, 0x6A, 0x39, 0x42, 0x00, 0x6C, 0x4E, 0x75 };

static bool kof94_patch(const char *set, int width)
{
    (void)set;
    int margin = (width - SCREEN_W) / 2;
    int L = (margin + 15) / 16;
    if (getenv("NGL_KOF94_SHIFT")) L = atoi(getenv("NGL_KOF94_SHIFT"));
    if (L > 4) L = 4;   /* 22 + 2L stays below 32 (the widest 480 picture keeps 16 black pixels each side) */
    int cols = 22 + 2 * L;
    if (getenv("NGL_KOF94_COLS")) cols = atoi(getenv("NGL_KOF94_COLS"));
    if (L < 0 || L > 7 || cols < 22 || cols > 32) return false;
    if (memcmp(ng->prom + 0x21AA, start_orig, sizeof start_orig) || memcmp(ng->prom + 0x1948, tail_orig, sizeof tail_orig)
        || memcmp(ng->prom + 0x198C, tail_orig, sizeof tail_orig) || memcmp(ng->prom + 0x1C7E, draw_orig, sizeof draw_orig)
        || memcmp(ng->prom + 0x35BD2, camera_orig, sizeof camera_orig)) {
        port_log("kof94: unexpected program at the layer routine - not patched\n");
        return false;
    }
    static const uint8_t sr_orig[12] = { 0x70, 0x14, 0x61, 0x00, 0x00, 0x54, 0x20, 0x3C, 0x00, 0x00, 0x01, 0x40 };
    static const uint8_t sl_orig[16] = { 0x70, 0x00, 0x30, 0x3C, 0xFF, 0xFE, 0x61, 0x00, 0x00, 0x3A, 0x70, 0x00, 0x30, 0x3C, 0xFF, 0xE0 };
    if (memcmp(ng->prom + 0x18B0, sr_orig, sizeof sr_orig) || memcmp(ng->prom + 0x18C6, sl_orig, sizeof sl_orig)) {
        port_log("kof94: unexpected program at the column streaming - not patched\n");
        return false;
    }
    /* four routines in unused (zero) space near the end of the first MB */
    const uint32_t t1 = 0x0FF800, t2 = 0x0FF840, t3 = 0x0FF880, t4 = 0x0FF900, t5 = 0x0FF980, t6 = 0x0FFA00;
    for (uint32_t a = t1; a < t6 + 0x40; a++) if (ng->prom[a]) { port_log("kof94: no free space for the layer routines\n"); return false; }

    /* layers of n columns (n <= 22) get n + 2L when that falls in 23-31, a range no layer has originally
     * (they have 11-22 or 32): the routines below recognise a widened layer by it (+$60), and by being unzoomed
     * (+$68 = $FF), and leave every other layer as it was */
    const int add = cols - 22;
    int n = 0;
    for (uint32_t a = 0; a + 6 <= 0x100000 && a + 6 <= ng->prom_size; a += 2) {
        const uint8_t *q = ng->prom + a;
        if (q[0] == 0x19 && q[1] == 0x7C && q[2] == 0 && q[4] == 0 && q[5] == 0x60 && q[3] <= 22 && q[3] + add >= 23 && q[3] + add <= 31) {
            uint8_t c = (uint8_t)(q[3] + add); put(a + 3, &c, 1); n++; }
    }
#define IS_WIDE(skip) 0x0C, 0x2C, 0x00, 0xFF, 0x00, 0x68, 0x66, (uint8_t)((skip) + 16), \
                      0x0C, 0x2C, 0x00, 23, 0x00, 0x60, 0x65, (uint8_t)((skip) + 8), 0x0C, 0x2C, 0x00, 31, 0x00, 0x60, 0x62, (uint8_t)(skip)
    /* (IS_WIDE(k): cmpi.b #$FF,($68,A4) / bne.s / cmpi.b #23,($60,A4) / bcs.s / cmpi.b #31,($60,A4) / bhi.s, all
     * skipping the next k bytes) */

    /* $21AA: +$6C = +$6A + (((scroll >> 4) - L) & 31) */
    uint8_t r1[] = {
        0x08, 0x2C, 0x00, 0x02, 0x00, 0x6E,        /* btst #2,($6E,A4) */
        0x66, 0x2C,                                /* bne.s done */
        0x30, 0x2C, 0x00, 0x78,                    /* move.w ($78,A4),D0 */
        0xE8, 0x48,                                /* lsr.w #4,D0 */
        IS_WIDE(2),
        (uint8_t)(0x51 | (L & 7) << 1), 0x40,      /* subq.w #L,D0 (L 1-7; 0 = nop below) */
        0x02, 0x40, 0x00, 0x1F,                    /* andi.w #$1F,D0 */
        0xD0, 0x6C, 0x00, 0x6A,                    /* add.w ($6A,A4),D0 */
        0x39, 0x40, 0x00, 0x6C,                    /* move.w D0,($6C,A4) */
        0x4E, 0x75 };                              /* done: rts */
    if (L == 0) { r1[38] = 0x4E; r1[39] = 0x71; }  /* nop */
    /* $1948 and $198C, the end of $1908 and $1956 (streaming), which keep +$6C during a fight: the same */
    uint8_t r2[] = {
        IS_WIDE(2),
        (uint8_t)(0x51 | (L & 7) << 1), 0x42,      /* subq.w #L,D2 */
        0x02, 0x42, 0x00, 0x1F,                    /* andi.w #$1F,D2 */
        0xD4, 0x6C, 0x00, 0x6A,                    /* add.w ($6A,A4),D2 */
        0x39, 0x42, 0x00, 0x6C,                    /* move.w D2,($6C,A4) */
        0x4E, 0x75 };                              /* rts */
    if (L == 0) { r2[24] = 0x4E; r2[25] = 0x71; }
    /* column streaming: $18B0 loads the column entering on the right (ring index +20 via $1908, map X +320 via
     * $199A, then the loader $1B4E), $18C6 the one on the left (index -2, X -32); L columns further out */
    const uint16_t rx = (uint16_t)(0x140 + 16 * L), li = (uint16_t)(0xFFFE - L), lx = (uint16_t)(0xFFE0 - 16 * L);
    uint8_t r3[] = {
        0x70, 0x14,                                /* moveq #$14,D0 */
        IS_WIDE(2),
        0x70, (uint8_t)(0x14 + L),                 /* moveq #$14+L,D0 */
        0x4E, 0xB9, 0x00, 0x00, 0x19, 0x08,        /* jsr $1908 */
        0x20, 0x3C, 0x00, 0x00, 0x01, 0x40,        /* move.l #$140,D0 */
        IS_WIDE(6),
        0x20, 0x3C, 0x00, 0x00, (uint8_t)(rx >> 8), (uint8_t)rx,
        0x4E, 0xB9, 0x00, 0x00, 0x19, 0x9A,        /* jsr $199A */
        0x4E, 0xF9, 0x00, 0x00, 0x1B, 0x4E };      /* jmp $1B4E */
    uint8_t r4[] = {
        0x70, 0x00, 0x30, 0x3C, 0xFF, 0xFE,        /* moveq #0,D0 / move.w #-2,D0 */
        IS_WIDE(4),
        0x30, 0x3C, (uint8_t)(li >> 8), (uint8_t)li,
        0x4E, 0xB9, 0x00, 0x00, 0x19, 0x08,        /* jsr $1908 */
        0x70, 0x00, 0x30, 0x3C, 0xFF, 0xE0,        /* moveq #0,D0 / move.w #-$20,D0 */
        IS_WIDE(4),
        0x30, 0x3C, (uint8_t)(lx >> 8), (uint8_t)lx,
        0x4E, 0xB9, 0x00, 0x00, 0x19, 0x9A,        /* jsr $199A */
        0x4E, 0xF9, 0x00, 0x00, 0x1B, 0x4E };      /* jmp $1B4E */
    /* $1C7E, where the layer drawing reads +$6C: first re-stream one column of the window per frame (the
     * counter is the layer object's unused last byte, +$FF), so columns the stage-start fill ($244C, 32 columns
     * of map chunks) or the vertical streaming (24 columns) did not cover are right within half a second */
    uint8_t r5[] = {
        IS_WIDE(50),
        0x48, 0xE7, 0xFF, 0xFE,                    /* movem.l D0-D7/A0-A6,-(A7) */
        0x70, 0x00,                                /* moveq #0,D0 */
        0x10, 0x2C, 0x00, 0xFF,                    /* move.b ($FF,A4),D0 */
        0x52, 0x2C, 0x00, 0xFF,                    /* addq.b #1,($FF,A4) */
        0x02, 0x40, 0x00, 0x1F,                    /* andi.w #$1F,D0 */
        (uint8_t)(0x51 | ((2 + L) & 7) << 1), 0x40, /* subq.w #2+L,D0: ring index -2-L .. 29-L */
        0x3A, 0x00,                                /* move.w D0,D5 */
        0x4E, 0xB9, 0x00, 0x00, 0x19, 0x08,        /* jsr $1908 */
        0x70, 0x00,                                /* moveq #0,D0 */
        0x30, 0x05,                                /* move.w D5,D0 */
        0xE9, 0x48,                                /* lsl.w #4,D0 */
        0x4E, 0xB9, 0x00, 0x00, 0x19, 0x9A,        /* jsr $199A */
        0x4E, 0xB9, 0x00, 0x00, 0x1B, 0x4E,        /* jsr $1B4E */
        0x4C, 0xDF, 0x7F, 0xFF,                    /* movem.l (A7)+,D0-D7/A0-A6 */
        0x3E, 0x2C, 0x00, 0x6C, 0x9E, 0x6C, 0x00, 0x6A,  /* the replaced move.w ($6C,A4),D7 / sub.w ($6A,A4),D7 */
        0x4E, 0x75 };                              /* rts */
#undef IS_WIDE
    _Static_assert(sizeof r1 <= 0x40 && sizeof r2 <= 0x40 && sizeof r3 <= 0x80 && sizeof r4 <= 0x80 && sizeof r5 <= 0x60, "routine sizes");
    put(t1, r1, sizeof r1);
    put(t2, r2, sizeof r2);
    put(t3, r3, sizeof r3);
    put(t4, r4, sizeof r4);
    put(t5, r5, sizeof r5);
    if (!getenv("NGL_KOF94_NOREFRESH")) {
        uint8_t h[8] = { 0x4E, 0xB9, (uint8_t)(t5 >> 24), (uint8_t)(t5 >> 16), (uint8_t)(t5 >> 8), (uint8_t)t5, 0x4E, 0x71 };
        put(0x1C7E, h, sizeof h);                  /* jsr t5 / nop */
    }
    uint8_t j[6] = { 0x4E, 0xF9 };
    uint32_t at[5] = { 0x21AA, 0x1948, 0x198C, 0x18B0, 0x18C6 }, to[5] = { t1, t2, t2, t3, t4 };
    for (int i = 0; i < 5; i++) {
        j[2] = (uint8_t)(to[i] >> 24); j[3] = (uint8_t)(to[i] >> 16); j[4] = (uint8_t)(to[i] >> 8); j[5] = (uint8_t)to[i];
        put(at[i], j, sizeof j);
    }
    /* the camera's limits, set for every stage by $35B3A: the camera ($5008 left, $4FFC right) and the two
     * parallax layers ($500C/$5000, $5010/$5004), longs with the pixels in the high word. The stages' ends lie
     * 8 pixels inside the original picture: every limit moves margin + 8 pixels inwards, in each layer's own
     * pixels (the layers' limits follow from the camera's at a slower or faster rate, so the routine's end, its
     * last store and rts, becomes a jmp to the adjustment) */
    int cl = margin + 8, cr = margin + 8;
    if (getenv("NGL_KOF94_CAMLEFT")) cl = atoi(getenv("NGL_KOF94_CAMLEFT"));
    if (getenv("NGL_KOF94_CAMRIGHT")) cr = atoi(getenv("NGL_KOF94_CAMRIGHT"));
    uint8_t r6[56] = { 0x2B, 0x41, 0x50, 0x10 };               /* move.l D1,($5010,A5) */
    static const uint16_t lim_at[6] = { 0x5008, 0x500C, 0x5010, 0x4FFC, 0x5000, 0x5004 };
    for (int i = 0; i < 6; i++) {
        uint8_t *q = r6 + 4 + 8 * i;
        q[0] = i < 3 ? 0x06 : 0x04; q[1] = 0xAD;                 /* addi.l / subi.l #imm,(d16,A5) */
        int v = i < 3 ? cl : cr;
        q[2] = (uint8_t)(v >> 8); q[3] = (uint8_t)v; q[4] = 0; q[5] = 0;
        q[6] = (uint8_t)(lim_at[i] >> 8); q[7] = (uint8_t)lim_at[i];
    }
    r6[52] = 0x4E; r6[53] = 0x75;                             /* rts */
    put(t6, r6, 54);
    uint8_t jc[6] = { 0x4E, 0xF9, (uint8_t)(t6 >> 24), (uint8_t)(t6 >> 16), (uint8_t)(t6 >> 8), (uint8_t)t6 };
    put(0x35BD2, jc, sizeof jc);
    port_log("kof94: %d stage layers widened by %d columns, shifted %d columns left (work in progress)\n", n, add, L);
    return n > 0;
}

/* Outside fights the screens are drawn for 320 pixels, and sprites parked just beyond the right edge (the team
 * select's logo and globe continue there) would show in the margins: a sprite column wholly at X 320-495 is
 * hidden, unless a widened stage layer is being drawn (a fight, where fighters and effects may stand in the
 * margins). */
static int kof94_extend(const uint16_t *vram, int screen_w, NglExtraSprite *out, int max)
{
    (void)screen_w; (void)out; (void)max;
    static int sx[381], sy[381], srows[381];
    int x = 0, y = 0, rows = 0, zx = 15;
    for (int n = 1; n < 381; n++) {
        uint16_t ctl = vram[0x8200 + n], zoom = vram[0x8000 + n];
        if (ctl & 0x40) x = (x + zx + 1) & 0x1FF;
        else { y = ctl >> 7; x = vram[0x8400 + n] >> 7; rows = ctl & 0x3F; }
        zx = (zoom >> 8) & 0x0F;
        sx[n] = x; sy[n] = y; srows[n] = rows;
    }
    /* a fight: a widened stage layer is being drawn. Its object (work RAM, $100 apart, at $xx7C: $10907C...)
       has +$68 = $FF and +$60 = 23-31, and the drawing routine's column refresh (t5) counts +$FF every frame */
    static uint8_t last[0x30];
    bool fight = false;
    for (int k = 0; k < 0x30; k++) {
        const uint8_t *o = ng->ram + 0x108000 + k * 0x100 + 0x7C;
        bool wide = o[0x68] == 0xFF && o[0x60] >= 23 && o[0x60] <= 31;
        if (wide && o[0xFF] != last[k]) fight = true;
        last[k] = o[0xFF];
    }
    if (fight) return 0;
    for (int n = 1; n < 381; n++)
        if (srows[n] && sx[n] >= SCREEN_W && sx[n] <= 0x200 - 16 - 1) ngl_slot_hide[n] = 1;
    return 0;
}

const WideModule wide_kof94 = {
    .name = "kof94",
    .match = kof94_match,
    .patch = kof94_patch,
    .extend = kof94_extend,
    .frame = NULL,
    .shadow_palette = -1,
};
