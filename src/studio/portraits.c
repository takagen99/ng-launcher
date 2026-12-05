/* KOF Studio: KOF98 win portraits. For each character, a scripted Team VS match is won with player 1's team
 * set to that character three times ($10A84E-$10A850, written on the order screen, after the selection); the win screen's portrait (a
 * run of sprite columns in palette $FF, 10+ tiles high) is saved as an RGBA PNG with a transparent background,
 * at the game's resolution, once its colours have stopped fading in. Files: portrait_<char>_<first tile>.png. */
#include "studio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { int slot, cols, rows, y; uint32_t first; } Portrait;

/* checksum of the palettes a portrait's tiles use (they fade in) */
static uint32_t portrait_pal_sum(const Portrait *p)
{
    uint32_t h = 2166136261u;
    for (int c = 0; c < p->cols; c++)
        for (int r = 0; r < p->rows; r++) {
            uint16_t at = ng->vram[(p->slot + c) * 64 + r * 2 + 1];
            const uint16_t *pl = &ng->pal[ng->pal_bank][(at >> 8) << 4];
            for (int k = 0; k < 16; k++) { h ^= pl[k]; h *= 16777619u; }
        }
    return h;
}

static bool find_portrait(Portrait *p)
{
    /* only on the win screen: its background is the "WINNER" stone, first tile $08DD0, in the first columns */
    const uint16_t *v = ng->vram;
    bool win_screen = false;
    for (int n = 1; n < 8 && !win_screen; n++) win_screen = v[n * 64] == 0x8DD0 && !(v[n * 64 + 1] & 0xF0);
    if (!win_screen) return false;
    /* every sprite column with its effective X, Y and height (a sticky column takes the chain's) */
    static int cx[381], cy[381], crow[381], cpal[381];
    int x = 0, y = 0, rows = 0;
    for (int n = 1; n < 381; n++) {
        uint16_t s3 = v[0x8200 + n];
        if (s3 & 0x40) x = (x + 16) & 0x1FF;
        else { x = v[0x8400 + n] >> 7; y = s3 >> 7; rows = s3 & 0x3F; }
        cx[n] = x; cy[n] = y; crow[n] = rows; cpal[n] = -1;
        for (int r = 0; r < rows && r < 32; r++) {
            uint16_t lo = v[n * 64 + r * 2], at = v[n * 64 + r * 2 + 1];
            if (!lo && !(at & 0xF0)) continue;
            if (cpal[n] < 0) cpal[n] = at >> 8; else if (cpal[n] != (at >> 8)) { cpal[n] = 0x100; break; }
        }
    }
    /* the portrait: 6+ adjacent columns 12+ tiles high, not the 20-column background that starts at X 0 (the
       palettes differ per character: Kyo's is all $FF, Athena's $18-$1F) */
    Portrait best = { 0 };
    for (int n = 1; n < 381; n++) {
        if (crow[n] < 12 || cpal[n] < 0) continue;
        int e = n;
        while (e + 1 < 381 && crow[e + 1] == crow[n] && cy[e + 1] == cy[n] && cx[e + 1] == ((cx[e] + 16) & 0x1FF)) e++;
        if (e - n + 1 < 6 || (cx[n] == 0 && e - n + 1 >= 20)) { n = e; continue; }
        /* signature: the first tile drawn, column by column from the left (identifies the portrait) */
        uint32_t first = 0xFFFFFFFF;
        for (int k = n; k <= e && first == 0xFFFFFFFF; k++)
            for (int r = 0; r < crow[k] && r < 32 && first == 0xFFFFFFFF; r++) {
                uint32_t t = v[k * 64 + r * 2] | (uint32_t)(v[k * 64 + r * 2 + 1] & 0xF0) << 12;
                if (t) first = t;
            }
        if ((e - n + 1) * crow[n] > best.cols * best.rows) {   /* the largest block: team mates are smaller */
            best.slot = n; best.cols = e - n + 1; best.rows = crow[n]; best.y = cy[n]; best.first = first;
        }
        n = e;
    }
    if (!best.cols) return false;
    *p = best;
    return true;
}

static bool save_portrait(const Portrait *p, const char *path)
{
    int w = p->cols * 16, h = p->rows * 16;
    uint32_t *img = calloc((size_t)w * h, 4);
    uint8_t px[256];
    for (int c = 0; c < p->cols; c++)
        for (int r = 0; r < p->rows; r++) {
            int n = p->slot + c;
            uint16_t lo = ng->vram[n * 64 + r * 2], at = ng->vram[n * 64 + r * 2 + 1];
            uint32_t t = lo | (uint32_t)(at & 0xF0) << 12;
            if (!t) continue;
            tile_decode(t, px);
            for (int y = 0; y < 16; y++)
                for (int x = 0; x < 16; x++) {
                    int sx = (at & 1) ? 15 - x : x, sy = (at & 2) ? 15 - y : y, ci = px[sy * 16 + sx];
                    if (ci) img[(size_t)(r * 16 + y) * w + c * 16 + x] = color_argb(ng->pal[ng->pal_bank][((at >> 8) << 4) | ci]);
                }
        }
    bool ok = png_write(path, img, w, h);
    free(img);
    return ok;
}

int studio_extract_portraits(const char *base_script, const char *dir, int first, int last)
{
    int saved = 0;
    for (int c = first; c <= last; c++) {
        studio_script_clear();
        if (!studio_script_load(base_script)) { fprintf(stderr, "cannot read %s\n", base_script); return saved; }
        for (int k = 0; k < 3; k++) studio_script_poke(3450, 3950, 0x10A84E + (uint32_t)k, (uint8_t)c);
        studio_reset();
        Portrait p = { 0 }, prev = { 0 };
        uint32_t pal_prev = 0;
        int stable = 0;
        bool done = false;
        while (ng->frame < 14000 && !done) {
            uint8_t a = 0, b = 0, st = 0;
            studio_script_input(&a, &b, &st);
            studio_frame(a, b, st);
            if (ng->frame < 4500 || ng->frame % 2) continue;
            bool got = find_portrait(&p);
            if (getenv("NGL_PORTRAIT_DEBUG") && ng->frame % 100 == 0)
                fprintf(stderr, "  frame %llu: portrait %s slot %d cols %d first %05X stable %d\n", (unsigned long long)ng->frame, got ? "yes" : "no", p.slot, p.cols, p.first, stable);
            if (!got) { stable = 0; continue; }
            uint32_t pal = portrait_pal_sum(&p);
            if (p.first == prev.first && pal == pal_prev) stable++;
            else stable = 0;
            prev = p; pal_prev = pal;
            if (stable >= 5) {
                char path[1100];
                snprintf(path, sizeof path, "%s/portrait_%02X_%05X.png", dir, c, p.first);
                if (save_portrait(&p, path)) { saved++; fprintf(stderr, "character %02X: %s (%dx%d tiles, frame %llu)\n", c, path, p.cols, p.rows, (unsigned long long)ng->frame); }
                done = true;
            }
        }
        if (!done) fprintf(stderr, "character %02X: no win portrait reached\n", c);
    }
    studio_script_clear();
    return saved;
}
