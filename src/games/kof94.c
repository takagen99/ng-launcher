/* STUDIO: the KOF94 module (src/widescreen.c has the registry). Under investigation (docs/KOF94-NOTES.md).
 *
 * No finished patches yet: KOF94 plays in 4:3 unless --wide-experimental widens it unpatched. For the
 * investigation, NGL_KOF94_COLS=N (with --wide-experimental) changes the stage layers that have 22 sprite
 * columns to N columns: the layer object's column count is the byte at +$60, set by
 *     move.b #$16,($60,A4)      19 7C 00 16 00 60
 * in each layer's setup (30 of 44 such instructions in the program; the layer routine at $001C90 keeps its
 * slots in a ring of 32, so up to 32 columns fit). */
#include "widescreen.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static bool kof94_match(const char *set) { return !strcasecmp(set, "kof94"); }

static bool kof94_patch(const char *set, int width)
{
    (void)set; (void)width;
    const char *e = getenv("NGL_KOF94_COLS");
    if (!e) return false;
    int cols = atoi(e);
    if (cols < 22 || cols > 32) return false;
    static const uint8_t pat[6] = { 0x19, 0x7C, 0x00, 0x16, 0x00, 0x60 };
    int n = 0;
    uint32_t end = ng->prom_size < 0x100000 ? ng->prom_size : 0x100000;
    for (uint32_t a = 0; a + 6 <= end; a += 2)
        if (!memcmp(ng->prom + a, pat, sizeof pat)) { ng->prom[a + 3] = (uint8_t)cols; ng->ram[a + 3] = (uint8_t)cols; n++; }
    port_log("kof94: %d stage layers set to %d columns (investigation)\n", n, cols);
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
