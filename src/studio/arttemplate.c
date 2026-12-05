/* KOF Studio: margin art templates for widescreen. For every 320-pixel background the widescreen module extends
 * on the current screen, writes bg_<first tile>.png: 480 x 224, indexed in the background's 16 colours, the
 * game's picture at X 80-399 and the margins as they are drawn now (mirrored) as a starting point. Paint the
 * margins, keep the 16 colours, and put the file in assets/kof98/: the launcher and the studio use it instead
 * of mirroring. Index 0 is "nothing" (the backdrop shows through). */
#include "studio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int studio_art_templates(const char *dir, char *msg, size_t msgn)
{
    WideBackground bg[8];
    int n = widescreen_backgrounds(bg, 8), written = 0;
    msg[0] = 0;
    const int W = 480, H = SCREEN_H, X0 = 80;
    for (int i = 0; i < n; i++) {
        uint8_t *img = calloc((size_t)W * H, 1);
        uint8_t px[256];
        for (int c = 0; c < 20; c++) {
            int s = bg[i].slot + c;
            uint16_t scb3 = ng->vram[0x8200 + s];
            int y = 0x200 - (scb3 >> 7), rows = scb3 & 0x3F;
            if (!rows) continue;
            for (int line = 0; line < H; line++) {
                int sl = (line + FIRST_VIS_LINE - y) & 0x1FF;
                if (rows <= 32 && sl >= rows * 16) continue;
                int r = (sl >> 4) & 0x1F, pr = sl & 15;
                uint16_t lo = ng->vram[s * 64 + r * 2], at = ng->vram[s * 64 + r * 2 + 1];
                tile_decode(lo | (uint32_t)(at & 0xF0) << 12, px);
                if (at & 2) pr ^= 15;
                for (int k = 0; k < 16; k++) img[(size_t)line * W + X0 + c * 16 + k] = px[pr * 16 + ((at & 1) ? 15 - k : k)];
            }
        }
        /* margins: mirrored at the picture's edge (its first and last columns with art) */
        int e0 = X0 + 16 * bg[i].first, e1 = X0 + 16 * (bg[i].last + 1);
        for (int line = 0; line < H; line++)
            for (int x = 0; x < W; x++) {
                int src = x < e0 ? e0 + (e0 - 1 - x) : x >= e1 ? e1 - 1 - (x - e1) : -1;
                if (src >= e0 && src < e1) img[(size_t)line * W + x] = img[(size_t)line * W + src];
            }
        uint32_t pal[16];
        for (int k = 0; k < 16; k++) pal[k] = color_argb(ng->pal[ng->pal_bank][((bg[i].pal & 0xFF) << 4) | k]);
        pal[0] = 0xFFFF00FFu;                  /* index 0: nothing - shown magenta in the editor */
        char path[1100];
        snprintf(path, sizeof path, "%s/bg_%05X.png", dir, bg[i].tile);
        if (png_write_indexed(path, img, W, H, pal, 16)) {
            written++;
            size_t l = strlen(msg);
            snprintf(msg + l, msgn - l, "%s%s", l ? ", " : "", path);
        }
        free(img);
    }
    if (!n) snprintf(msg, msgn, "no extended background on this screen (widescreen must be on)");
    return written;
}
