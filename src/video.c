/* LSPC model: line-based renderer for sprites (incl. zoom, sticky chains, auto animation) and the FIX layer,
 * plus VRAM port and raster timer. VRAM layout:
 *   $0000-$6FFF SCB1  tile numbers/attributes (64 words per sprite)
 *   $7000-$74FF FIX map (40 columns x 32 rows, column-wise)
 *   $8000       SCB2  zoom ($8000+n: bits 11-8 horizontal, 7-0 vertical)
 *   $8200       SCB3  Y/sticky/height
 *   $8400       SCB4  X */
#include "ngcd.h"
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include "m68k.h"
static int watch_vram = -1;

#define MAX_SPRITES      381
#define MAX_PER_LINE     96

/* byte k of a tile row -> bit plane spr_plane[k]; can be overridden via NGL_SPR_PLANES (diagnostics) */
static int spr_plane[4] = { 1, 0, 3, 2 };  /* NGCD: words byte-swapped compared to the cartridge format */

static uint32_t color_lut[0x10000];
static uint8_t  hzoom_mask[16][16];  /* [zoom][source pixel] = visible? */

/* order in which pixels are added when zooming horizontally. */
static const uint8_t hzoom_order[16] = { 8, 4, 12, 2, 14, 6, 10, 0, 9, 3, 15, 7, 13, 1, 11, 5 };

uint32_t video_color(uint16_t c)
{
    return color_lut[c];
}

static void build_color_lut(void)
{
    for (int c = 0; c < 0x10000; c++) {
        int r = ((c >> 8) & 0xF) << 1 | ((c >> 14) & 1);
        int g = ((c >> 4) & 0xF) << 1 | ((c >> 13) & 1);
        int b = ((c >> 0) & 0xF) << 1 | ((c >> 12) & 1);
        int dark = (c >> 15) & 1;
        /* 5 bits + dark bit -> 6-bit intensity -> 8 bits */
        r = (r << 1 | !dark); g = (g << 1 | !dark); b = (b << 1 | !dark);
        r = r * 255 / 63; g = g * 255 / 63; b = b * 255 / 63;
        color_lut[c] = 0xFF000000u | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
    }
}

static void build_hzoom(void)
{
    memset(hzoom_mask, 0, sizeof hzoom_mask);
    for (int z = 0; z < 16; z++)
        for (int k = 0; k <= z; k++)
            hzoom_mask[z][hzoom_order[k]] = 1;
}

/* fallback if 000-lo.lo is missing: uniform line selection. */
static void build_zoomy_fallback(void)
{
    for (int z = 0; z < 256; z++)
        for (int l = 0; l < 256; l++) {
            int src = (l <= z) ? (l * 256) / (z + 1) : 255;
            ng->zoomy[z << 8 | l] = (uint8_t)src; /* high nibble = tile, low = line */
        }
}

void video_init(const char *lo_rom_path)
{
    build_color_lut();
    build_hzoom();
    if (getenv("NGL_WATCH_VRAM")) watch_vram = (int)strtol(getenv("NGL_WATCH_VRAM"), NULL, 16);
    const char *pl = getenv("NGL_SPR_PLANES");
    if (ng->sys == SYS_AES) {          /* C-ROM pairs byte-interleaved: planes 0,2,1,3 (Geolith geo_lspc.c) */
        static const int cart_planes[4] = { 0, 2, 1, 3 };
        memcpy(spr_plane, cart_planes, sizeof spr_plane);
    }
    if (pl && strlen(pl) == 4) for (int k = 0; k < 4; k++) spr_plane[k] = pl[k] - '0';
    extern bool cart_have_lo;
    bool ok = ng->sys == SYS_AES && cart_have_lo;   /* cartridge: table already from the set */
    if (!ok && lo_rom_path) {
        FILE *f = fopen(lo_rom_path, "rb");
        if (f) {
            ok = fread(ng->zoomy, 1, 0x10000, f) == 0x10000;
            fclose(f);
        }
    }
    if (!ok) {
        port_log("note: 000-lo.lo not found, using a generated zoom table\n");
        build_zoomy_fallback();
    }
}

/* ---------- LSPC-Register --------------------------------------------- */
uint16_t video_lspc_read(uint32_t a)
{
    switch (a & 0xE) {
    case 0x0: case 0x2: return ng->vram[ng->vram_addr];
    case 0x4: return ng->vram_mod;
    case 0x6: case 0xE: {
        unsigned line = (unsigned)(ng->vpos + 0xF8) & 0x1FF;
        return (uint16_t)(line << 7 | (ng->anim_counter & 7));
    }
    }
    return 0xFFFF;
}

void video_lspc_write(uint32_t a, uint16_t v)
{
    switch (a & 0xE) {
    case 0x0: ng->vram_addr = v; break;
    case 0x2:
        if (ng->vram_addr == watch_vram) {
            /* STUDIO: with the stack's top longs, to see the callers */
            uint32_t sp = m68k_get_reg(NULL, M68K_REG_A7);
            port_log("VRAM[%04x]=%04x PC=%06x frame %llu line %d stack %08x %08x %08x %08x\n", ng->vram_addr, v,
                     m68k_get_reg(NULL, M68K_REG_PPC), (unsigned long long)ng->frame, ng->vpos,
                     bus_read32(sp), bus_read32(sp + 4), bus_read32(sp + 8), bus_read32(sp + 12));
        }
        ng->vram[ng->vram_addr] = v;
        ng->vram_addr = (uint16_t)((ng->vram_addr & 0x8000) | ((ng->vram_addr + ng->vram_mod) & 0x7FFF));
        break;
    case 0x4: ng->vram_mod = v; break;
    case 0x6: ng->lspc_mode = v; break;
    case 0x8: ng->timer_reload = (ng->timer_reload & 0xFFFF) | (uint32_t)v << 16; break;
    case 0xA:
        ng->timer_reload = (ng->timer_reload & 0xFFFF0000u) | v;
        if (ng->lspc_mode & 0x20) ng->timer_count = ng->timer_reload + 1;
        break;
    case 0xC: /* IRQ acknowledge: bit 1 = raster timer, bit 2 = VBlank */
        if (v & 2) ng->irq_pending &= ~(1 << IRQ_TIMER);
        if (v & 4) ng->irq_pending &= ~(1 << IRQ_VBLANK);
        m68k_update_irq();
        break;
    }
}

void video_end_frame(void)
{
    if (!(ng->lspc_mode & 0x08)) {
        if (ng->anim_timer == 0) {
            ng->anim_counter++;
            ng->anim_timer = (uint8_t)(ng->lspc_mode >> 8);
        } else {
            ng->anim_timer--;
        }
    }
}

/* ---------- pixel decoding -------------------------------------------- */
static inline int spr_pixel(const uint8_t *tile, int x, int y)
{
    int blk = (x < 8 ? 2 : 0) + (y >= 8 ? 1 : 0);
    const uint8_t *p = tile + blk * 32 + (y & 7) * 4;
    int s = x & 7;
    return ((p[0] >> s) & 1) << spr_plane[0] | ((p[1] >> s) & 1) << spr_plane[1] |
           ((p[2] >> s) & 1) << spr_plane[2] | ((p[3] >> s) & 1) << spr_plane[3];
}

static inline int fix_pixel(const uint8_t *tile, int x, int y)
{
    static const uint8_t col_off[4] = { 0x10, 0x18, 0x00, 0x08 };
    uint8_t v = tile[col_off[x >> 1] + y];
    return (x & 1) ? v >> 4 : v & 15;
}

/* ---------- widescreen (STUDIO, after neogeorecomp's video.c, MIT) ------------------------------------- */
int ngl_screen_w = SCREEN_W;
int (*ngl_extend)(const uint16_t *vram, int screen_w, NglExtraSprite *out, int max);
int16_t  ngl_slot_dx[384];
/* STUDIO: flicker to transparency. Games show some objects every other frame so a CRT blends them (shadows,
   some projectiles). Per pixel, the palette on top in the last frames is kept: a pixel that goes A-B-A is a
   flickering object and is shown as the mix of the two frames; pixels of the shadow palette darken instead. */
int      ngl_deflicker = 1;
int      ngl_deflicker_game = 1;
int      ngl_shadow_palette = -1;        /* set by a game module (KOF98: $FE), -1 none */
int      ngl_shadow_strength = 50;       /* percent of black under a shadow */
static uint16_t own_h1[MAX_SCREEN_W * SCREEN_H], own_h2[MAX_SCREEN_W * SCREEN_H];
static uint8_t  idx_h1[MAX_SCREEN_W * SCREEN_H];   /* the colour's index in its palette a frame ago */
static uint32_t raw_h1[MAX_SCREEN_W * SCREEN_H];
static int hist_w;

static inline uint32_t mix50(uint32_t a, uint32_t b)
{
    return 0xFF000000u | (((a & 0xFEFEFE) >> 1) + ((b & 0xFEFEFE) >> 1));
}
static inline uint32_t darken(uint32_t c, int pct)
{
    uint32_t r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
    r = r * (100 - pct) / 100; g = g * (100 - pct) / 100; b = b * (100 - pct) / 100;
    return 0xFF000000u | r << 16 | g << 8 | b;
}
uint8_t  ngl_slot_hide[384];
uint8_t  ngl_slot_bare[384];
uint32_t ngl_hide_tile_lo, ngl_hide_tile_hi;
uint32_t ngl_slot_rowmask[384];
uint32_t ngl_fix_spread;
int      ngl_fill_s0 = 0, ngl_fill_s1 = -1;
static int fill_l[SCREEN_H], fill_r[SCREEN_H];   /* per line: the fill's first and last pixel in the 320 columns */

/* copies of sprite columns asked for this frame, grouped by the sprite they copy */
#define MAX_EXTRA 256
static NglExtraSprite extra[MAX_EXTRA];
static int extra_at[MAX_SPRITES + 1];

static void collect_extra(void)
{
    NglExtraSprite got[MAX_EXTRA];
    ngl_hd.active = false;
    ngl_hd.bx0 = 0x7FFF; ngl_hd.bx1 = -1; ngl_hd.by0 = 0x7FFF;
    if (ngl_frame_hook) ngl_frame_hook(ng->vram, ngl_screen_w);
    memset(ngl_slot_dx, 0, sizeof ngl_slot_dx);
    memset(ngl_slot_hide, 0, sizeof ngl_slot_hide);
    memset(ngl_slot_bare, 0, sizeof ngl_slot_bare);
    ngl_hide_tile_lo = ngl_hide_tile_hi = 0;
    memset(ngl_slot_rowmask, 0, sizeof ngl_slot_rowmask);
    ngl_fix_spread = 0;
    ngl_fill_s0 = 0; ngl_fill_s1 = -1;
    int n = ngl_extend && ngl_screen_w > SCREEN_W ? ngl_extend(ng->vram, ngl_screen_w, got, MAX_EXTRA) : 0;
    if (n > MAX_EXTRA) n = MAX_EXTRA;
    int count[MAX_SPRITES + 1] = { 0 };
    for (int i = 0; i < n; i++) if (got[i].slot < MAX_SPRITES) count[got[i].slot + 1]++;
    extra_at[0] = 0;
    for (int k = 1; k <= MAX_SPRITES; k++) extra_at[k] = extra_at[k - 1] + count[k];
    int fill[MAX_SPRITES];
    memcpy(fill, extra_at, sizeof fill);
    for (int i = 0; i < n; i++) if (got[i].slot < MAX_SPRITES) extra[fill[got[i].slot]++] = got[i];
}

/* ---------- line renderer ----------------------------------------------- */
void video_render_line(int vpos, uint32_t *fb)
{
    const int W = ngl_screen_w, margin = (W - SCREEN_W) / 2;
    const uint16_t *pal = ng->pal[ng->pal_bank];
    uint32_t back = color_lut[pal[0xFFF]];
    if (vpos == FIRST_VIS_LINE) collect_extra();
    for (int x = 0; x < W; x++) fb[x] = back;
    if (!ng->video_enable) return;
    static uint16_t own[512];                 /* palette of the top sprite pixel, $FFFF none, $FFFE fix */
    static uint8_t pidx[512];                 /* STUDIO: and its colour's index in that palette */
    for (int x = 0; x < W; x++) { own[x] = 0xFFFF; pidx[x] = 0xFF; }

    /* 16-bit line buffer with palette index (0 = empty), indexed by screen column, 512 wide because sprite X
       wraps at 512: the left margin shows the X values just below 512 */
    static uint16_t line[512], lslot[512];  /* lslot: the sprite slot of each pixel (HD pictures) */
    memset(line, 0, sizeof line);

    if (!ng->spr_disable) {
        const uint16_t *vram = ng->vram;
        int y = 0, rows = 0, zoom_y = 0xFF, x = 0, zoom_x = 0xF;
        int drawn = 0, max_per_line = MAX_PER_LINE * W / SCREEN_W;   /* more background columns when wider */
        uint8_t anim = ng->anim_counter;
        uint32_t crom_tiles = ng->crom_size / 128, crom_mask = 1;
        while (crom_mask < crom_tiles) crom_mask <<= 1;
        crom_mask--;
        bool anim_off = ng->lspc_mode & 0x08;
        /* STUDIO: HD picture: sprites behind it go to tline, the original picture's shape to pline; once its
           slots are done, tline joins the line except where the original picture was opaque */
        static uint16_t tline[512], tslot[512];
        static uint8_t pline[512];
        static int nocover = -1; if (nocover < 0) nocover = getenv("NGL_HD_NOCOVER") != NULL;
        const bool hdsplit = !nocover && ngl_hd.active && ngl_hd.cover0 > 0 && ngl_hd.cover0 < ngl_hd.slot0;
        bool merged = !hdsplit;
        if (hdsplit) memset(tline, 0, sizeof tline);
        if (ngl_hd.active) memset(pline, 0, sizeof pline);
#define HD_MERGE() do { for (int i_ = 0; i_ < 512; i_++) if (tline[i_] && !pline[i_]) { line[i_] = tline[i_]; lslot[i_] = tslot[i_]; } merged = true; } while (0)

        for (int n = 1; n < MAX_SPRITES && drawn < max_per_line; n++) {
            if (!merged && n > ngl_hd.slot1) HD_MERGE();
            uint16_t scb2 = vram[0x8000 + n], scb3 = vram[0x8200 + n], scb4 = vram[0x8400 + n];
            if (scb3 & 0x40) {
                x = (x + zoom_x + 1) & 0x1FF;
                zoom_x = (scb2 >> 8) & 0xF;
            } else {
                y = 0x200 - (scb3 >> 7);
                rows = scb3 & 0x3F;
                zoom_y = scb2 & 0xFF;
                x = scb4 >> 7;
                zoom_x = (scb2 >> 8) & 0xF;
            }
            if (rows == 0) continue;

            int sline = (vpos - y) & 0x1FF;
            int zline = sline & 0xFF;
            bool invert = sline & 0x100;
            if (rows > 0x20) {
                /* endless height: the pattern repeats mirrored */
                if (invert) zline ^= 0xFF;
                int period = (zoom_y + 1) << 1;
                zline %= period;
                if (zline > zoom_y) { zline = period - 1 - zline; invert = !invert; }
            } else {
                if (sline >= rows * 16) continue;
                if (invert) zline ^= 0xFF;
            }
            if (ngl_slot_hide[n]) continue;          /* a widescreen module hid it (counts as not drawn) */
            const bool portrait = ngl_hd.active && n >= ngl_hd.slot0 && n <= ngl_hd.slot1;
            if (!portrait) drawn++;
            uint16_t *dline = line, *dslot = lslot;  /* where this sprite's pixels go */
            if (hdsplit && !portrait && n >= ngl_hd.cover0 && n < ngl_hd.slot0) { dline = tline; dslot = tslot; }
            uint8_t zy = ng->zoomy[zoom_y << 8 | zline];
            int tile_row = zy >> 4, pix_row = zy & 0xF;
            if (invert) { tile_row ^= 0x1F; pix_row ^= 0xF; }
            tile_row &= 0x1F;

            uint16_t lo = vram[n * 64 + tile_row * 2];
            uint16_t attr = vram[n * 64 + tile_row * 2 + 1];
            uint32_t tile = lo | (uint32_t)(attr & 0xF0) << 12;
            if (tile >= ngl_hide_tile_lo && tile < ngl_hide_tile_hi) continue;   /* STUDIO: left out */
            if (ngl_slot_rowmask[n] >> tile_row & 1) continue;
            if (!anim_off) {
                if (attr & 0x08) tile = (tile & ~7u) | (anim & 7);
                else if (attr & 0x04) tile = (tile & ~3u) | (anim & 3);
            }
            const uint8_t *td;
            if (ng->sys == SYS_AES) {     /* cartridge: C-ROM; tile number masked like the address decoding */
                if (tile >= crom_tiles) { tile &= crom_mask; if (tile >= crom_tiles) continue; }
                td = &ng->crom[tile * 128];
            } else {
                tile &= 0x7FFF; /* 4 MiB sprite RAM = 32768 tiles */
                td = &ng->spr[tile * 128];
            }
            if (attr & 2) pix_row ^= 0xF;
            uint16_t pbase = (uint16_t)((attr >> 8) << 4);
            /* the sprite itself, then the copies a widescreen module asked for (same line of the same tiles) */
            for (int e = -1; e < (margin > 0 ? extra_at[n + 1] - extra_at[n] : 0); e++) {
                if (e < 0 && ngl_slot_bare[n]) continue;
                const NglExtraSprite *cp = e < 0 ? NULL : &extra[extra_at[n] + e];
                bool hflip = (attr & 1) ^ (cp ? cp->flip : 0);
                int ox = ((cp ? cp->x : x + ngl_slot_dx[n]) + margin) & 0x1FF;
                if (cp && cp->art) {             /* margin art, drawn through palette RAM so it fades along */
                    const uint8_t *a = cp->art + (sline & 0x1FF) * 16;
                    uint16_t ab = (uint16_t)((cp->pal & 0xFF) << 4);
                    for (int k = 0; k < 16; k++, ox++) if (a[k]) {
                        if (portrait) { pline[ox & 0x1FF] = 1; continue; }
                        dline[ox & 0x1FF] = (uint16_t)(ab | a[k]) | 0x8000; dslot[ox & 0x1FF] = (uint16_t)n;
                    }
                    continue;
                }
                if (cp && cp->colour == 0xFF) {    /* STUDIO: the tile's main colour across the 16 pixels */
                    int count[16] = { 0 }, dom = 0;
                    for (int yy = 0; yy < 16; yy++) for (int k = 0; k < 16; k++) count[spr_pixel(td, k, yy)]++;   /* (the tile's: no streaks) */
                    for (int k = 1; k < 16; k++) if (count[k] > count[dom] || !dom) dom = count[k] ? k : dom;
                    if (dom) for (int k = 0; k < 16; k++, ox++) { dline[ox & 0x1FF] = (uint16_t)(pbase | dom) | 0x8000; dslot[ox & 0x1FF] = (uint16_t)n; }
                    continue;
                }
                for (int k = 0; k < 16; k++) {
                    int sx = hflip ? 15 - k : k;
                    if (!hzoom_mask[zoom_x][k]) continue;
                    int c = spr_pixel(td, sx, pix_row);
                    if (c && cp && cp->colour) c = cp->colour;
                    if (c && portrait) pline[ox & 0x1FF] = 1;
                    else if (c) { dline[ox & 0x1FF] = (uint16_t)(pbase | c) | 0x8000; dslot[ox & 0x1FF] = (uint16_t)n; }
                    ox++;
                }
            }
        }
        if (!merged) HD_MERGE();
#undef HD_MERGE
        if (ngl_fill_s1 >= ngl_fill_s0 && vpos >= FIRST_VIS_LINE && vpos < FIRST_VIS_LINE + SCREEN_H) {
            int Lf = vpos - FIRST_VIS_LINE, l = -1, r = -1;
            for (int i = margin; i < margin + SCREEN_W; i++)
                if (line[i] && lslot[i] >= ngl_fill_s0 && lslot[i] <= ngl_fill_s1) { if (l < 0) l = i; r = i; }
            fill_l[Lf] = l; fill_r[Lf] = r;
        }
        if (ngl_hd.active) {
            int Lp = vpos - FIRST_VIS_LINE;
            for (int i = 0; i < W; i++) if (pline[i]) {
                if (i < ngl_hd.bx0) ngl_hd.bx0 = i;
                if (i > ngl_hd.bx1) ngl_hd.bx1 = i;
                if (Lp < ngl_hd.by0) ngl_hd.by0 = Lp;
            }
        }
        for (int i = 0; i < W; i++)
            if (line[i]) { fb[i] = color_lut[pal[line[i] & 0xFFF]]; own[i] = (uint16_t)((line[i] & 0xFFF) >> 4); pidx[i] = (uint8_t)(line[i] & 15); }
    }

    if (!ng->fix_disable) {
        int row = (vpos >> 3) & 31, py = vpos & 7;
        /* cartridge with S data > 128 KiB: row/column banks (MAME neogeo_spr.cpp, BSD-3) */
        bool banked = ng->sys == SYS_AES && ng->fix_size > 0x20000 && cart_fix_banktype;
        int gbank[34] = { 0 };
        if (banked && cart_fix_banktype == 1) {
            int bank = 0, k = 0, y = 0;
            while (y < 32) {
                if (ng->vram[0x7500 + k] == 0x0200 && (ng->vram[0x7580 + k] & 0xff00) == 0xff00) {
                    bank = ng->vram[0x7580 + k] & 3;
                    gbank[y++] = bank;
                }
                gbank[y++] = bank;
                k += 2;
            }
        }
        uint32_t fmask = (ng->sys == SYS_AES && ng->fix_size ? ng->fix_size : 0x20000) - 1;
        uint32_t *fr = fb + margin;           /* the fix layer covers only the hardware width */
        /* games blank columns 0 and 39, which CRTs hid in the overscan; with margins they would be bars down the
           picture. A solid row at either edge (a band, not text) carries on through the margin instead. */
        int first = margin > 0 ? 1 : 0, last = margin > 0 ? 39 : 40;
        for (int col = first; col < last; col++) {
            uint16_t e = ng->vram[0x7000 + col * 32 + row];
            uint32_t code = e & 0xFFF;
            if (banked) {
                if (cart_fix_banktype == 1) code += 0x1000 * (gbank[(row - 2) & 31] ^ 3);
                else code += 0x1000 * (((ng->vram[0x7500 + ((row - 1) & 31) + 32 * (col / 6)] >> (5 - (col % 6)) * 2) & 3) ^ 3);
            }
            const uint8_t *td = &ng->fix[(code * 32) & fmask];
            const uint16_t *pp = &pal[(e >> 12) << 4];
            bool solid = true;
            /* spread rows (e.g. the credits): the left half goes to the left edge, the right half to the right */
            bool spread = margin > 0 && (ngl_fix_spread >> row & 1);
            int cx = col * 8 + (spread ? (col < 20 ? -margin : margin) : 0);
            for (int k = 0; k < 8; k++) {
                int c = fix_pixel(td, k, py);
                if (c) { fr[cx + k] = color_lut[pp[c]]; if (cx + k + margin >= 0 && cx + k + margin < W) own[cx + k + margin] = 0xFFFE; }
                else solid = false;
            }
            if (margin > 0 && solid && !spread && (col == first || col == last - 1)) {
                /* a band only: the next column in shows the same pixels on this line (a diagonal stroke ending at
                   the edge, as the win screen's slash, would otherwise be smeared across the margin) */
                int nc = col == first ? col + 1 : col - 1;
                uint16_t ne = ng->vram[0x7000 + nc * 32 + row];
                uint32_t ncode = ne & 0xFFF;
                if (banked) {
                    if (cart_fix_banktype == 1) ncode += 0x1000 * (gbank[(row - 2) & 31] ^ 3);
                    else ncode += 0x1000 * (((ng->vram[0x7500 + ((row - 1) & 31) + 32 * (nc / 6)] >> (5 - (nc % 6)) * 2) & 3) ^ 3);
                }
                const uint8_t *ntd = &ng->fix[(ncode * 32) & fmask];
                const uint16_t *npp = &pal[(ne >> 12) << 4];
                bool band = true;
                for (int k = 0; k < 8 && band; k++) band = npp[fix_pixel(ntd, k, py)] == pp[fix_pixel(td, k, py)] && fix_pixel(ntd, k, py);
                if (!band) continue;
                int from = col == first ? -margin : (col + 1) * 8, to = col == first ? col * 8 : SCREEN_W + margin;
                for (int xx = from; xx < to; xx++) fr[xx] = color_lut[pp[fix_pixel(td, xx & 7, py)]];
            }
        }
    }

    int L = vpos - FIRST_VIS_LINE;
    /* HD picture: mark what lies above it (the fix layer, sprites after its slots) */
    if (ngl_hd.active && L >= ngl_hd.y && L < ngl_hd.y + ngl_hd.h && L >= 0 && L < SCREEN_H)
        for (int x = 0; x < W; x++)            /* the whole width: the HD image may reach past its rectangle */
            ngl_hd_mask[L * W + x] = own[x] == 0xFFFE || (own[x] < 0x100 && lslot[x] > ngl_hd.slot1);

    /* flicker to transparency (see above) */
    if (ngl_deflicker && ngl_deflicker_game && L >= 0 && L < SCREEN_H) {
        if (hist_w != W) {                    /* new width: no history yet */
            memset(own_h1, 0xFF, sizeof own_h1); memset(own_h2, 0xFF, sizeof own_h2); hist_w = W;
        }
        uint16_t *h1 = own_h1 + L * W, *h2 = own_h2 + L * W;
        uint32_t *r1 = raw_h1 + L * W;
        uint8_t *i1 = idx_h1 + L * W;
        for (int x = 0; x < W; x++) {
            uint16_t o0 = own[x], o1 = h1[x], o2 = h2[x];
            uint32_t cur = fb[x];
            /* (a palette flash - the same art in another palette every other frame, as KOF94's MAX mode - keeps
               the colour index: not flicker) */
            if (o0 == o2 && o1 != o0 && (o0 < 0x100 || o1 < 0x100) && pidx[x] != i1[x]) {
                if ((int)o0 == ngl_shadow_palette) fb[x] = darken(r1[x], ngl_shadow_strength);
                else if ((int)o1 == ngl_shadow_palette) fb[x] = darken(cur, ngl_shadow_strength);
                else fb[x] = mix50(cur, r1[x]);
            }
            h2[x] = o1; h1[x] = o0; r1[x] = cur; i1[x] = pidx[x];
        }
    }

    /* STUDIO: lines the game fills with one colour across its 320 columns, 8 or more alike in a row (letterbox
       bars closing in, a flash; not a single line of a picture), have that colour in the margins too, whatever
       they are drawn with: each line's colour is noted here, the margins filled on the last line */
    static uint32_t solid_c[SCREEN_H], solid_b[SCREEN_H];
    static bool solid_l[SCREEN_H];
    if (margin > 0 && L >= 0 && L < SCREEN_H) {
        uint32_t c = fb[margin];
        bool solid = true;
        for (int x = margin + 1; x < margin + SCREEN_W && solid; x++) solid = fb[x] == c;
        solid_l[L] = solid; solid_c[L] = c; solid_b[L] = back;
        if (L == SCREEN_H - 1) {
            uint32_t *frame = fb - (size_t)(SCREEN_H - 1) * W;
            for (int y = 0; y < SCREEN_H;) {
                int e = y;
                if (solid_l[y]) while (e + 1 < SCREEN_H && solid_l[e + 1] && solid_c[e + 1] == solid_c[y]) e++;
                if (solid_l[y] && e - y + 1 >= 8)
                    for (int yy = y; yy <= e; yy++) {
                        uint32_t *row = frame + (size_t)yy * W;
                        bool plain_l = true, plain_r = true;  /* (only a margin nothing is drawn in, the backdrop:
                                                                  not the credits moved to the edges, nor a picture
                                                                  continued there) */
                        for (int x = 0; x < margin && plain_l; x++) plain_l = row[x] == solid_b[yy];
                        for (int x = margin + SCREEN_W; x < W && plain_r; x++) plain_r = row[x] == solid_b[yy];
                        if (plain_l) for (int x = 0; x < margin; x++) row[x] = solid_c[yy];
                        if (plain_r) for (int x = margin + SCREEN_W; x < W; x++) row[x] = solid_c[yy];
                    }
                y = e + 1;
            }
        }
    }

    if (ng->shadow)
        for (int x = 0; x < W; x++) fb[x] = (fb[x] >> 1 & 0x7F7F7F) | 0xFF000000u;

    /* STUDIO: the last line: a solid fill continues into the margins. On each line it reaches the edge of the
       320 columns, it goes on to where its own edge (a straight line fitted through the lines where that edge
       lies inside the picture) crosses the line; without such lines, through the whole margin. */
    if (L == SCREEN_H - 1 && margin > 0 && ngl_fill_s1 >= ngl_fill_s0) {
        uint32_t *frame = fb - (size_t)(SCREEN_H - 1) * W;
        for (int side = 0; side < 2; side++) {
            const int *edge = side ? fill_r : fill_l, clip = side ? margin + SCREEN_W - 1 : margin;
            double n = 0, sy = 0, sx = 0, syy = 0, sxy = 0;
            for (int y = 0; y < SCREEN_H; y++)
                if (edge[y] >= 0 && edge[y] != clip && edge[y] > margin && edge[y] < margin + SCREEN_W - 1) {
                    n++; sy += y; sx += edge[y]; syy += (double)y * y; sxy += (double)y * edge[y];
                }
            double den = n * syy - sy * sy;
            bool fit = n >= 8 && den > 0;
            double q = fit ? (n * sxy - sy * sx) / den : 0, p = fit ? (sx - q * sy) / n : 0;
            for (int y = 0; y < SCREEN_H; y++) {
                if (edge[y] != clip) continue;
                uint32_t c = frame[(size_t)y * W + clip];
                if (!side) {
                    int from = fit ? (int)floor(p + q * y + 0.5) : 0;
                    if (from < 0) from = 0;
                    for (int x = from; x < margin; x++) frame[(size_t)y * W + x] = c;
                } else {
                    int to = fit ? (int)floor(p + q * y + 0.5) : W - 1;
                    if (to > W - 1) to = W - 1;
                    for (int x = margin + SCREEN_W; x <= to; x++) frame[(size_t)y * W + x] = c;
                }
            }
        }
    }
}
