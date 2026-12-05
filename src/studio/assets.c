/* KOF Studio: decoders and encoders for the cartridge's asset formats, plus WAV/PNG files. */
#include "studio.h"
#include "miniz.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- sprites (C-ROM) -------------------------------------------------------------------------------
 * A 16x16 tile is 128 bytes: four 8x8 blocks (right-top, right-bottom, left-top, left-bottom), 4 bytes per row,
 * byte k holds bit plane cart_plane[k] of the row's 8 pixels, bit s = pixel x&7. Same as video.c. */
static const int cart_plane[4] = { 0, 2, 1, 3 };

uint32_t studio_tile_count(void) { return ng->crom_size / TILE_BYTES; }

void tile_decode(uint32_t tile, uint8_t out[256])
{
    memset(out, 0, 256);
    if (tile >= studio_tile_count()) return;
    const uint8_t *t = ng->crom + (size_t)tile * TILE_BYTES;
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            const uint8_t *p = t + ((x < 8 ? 2 : 0) + (y >= 8 ? 1 : 0)) * 32 + (y & 7) * 4;
            int s = x & 7, c = 0;
            for (int k = 0; k < 4; k++) c |= ((p[k] >> s) & 1) << cart_plane[k];
            out[y * 16 + x] = (uint8_t)c;
        }
}

void tile_encode(uint32_t tile, const uint8_t in[256])
{
    if (tile >= studio_tile_count()) return;
    uint8_t *t = ng->crom + (size_t)tile * TILE_BYTES;
    memset(t, 0, TILE_BYTES);
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            uint8_t *p = t + ((x < 8 ? 2 : 0) + (y >= 8 ? 1 : 0)) * 32 + (y & 7) * 4;
            int s = x & 7, c = in[y * 16 + x] & 15;
            for (int k = 0; k < 4; k++) p[k] |= (uint8_t)(((c >> cart_plane[k]) & 1) << s);
        }
}

/* ---------- colours: RGB555 + one shared "dark" bit; bit 15 dark, 14/13/12 R/G/B LSB, 11-8 R, 7-4 G, 3-0 B */
uint32_t color_argb(uint16_t c) { return video_color(c); }

uint16_t color_from_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    /* intensity (with dark = 0) is (v5 * 2 + 1) * 255 / 63 */
    int v[3] = { r, g, b }, q[3];
    for (int i = 0; i < 3; i++) {
        int k = (int)lround((v[i] * 63.0 / 255.0 - 1) / 2);
        q[i] = k < 0 ? 0 : k > 31 ? 31 : k;
    }
    return (uint16_t)((q[0] >> 1) << 8 | (q[1] >> 1) << 4 | (q[2] >> 1) |
                      (q[0] & 1) << 14 | (q[1] & 1) << 13 | (q[2] & 1) << 12);
}

/* ---------- ADPCM-A: exactly ymfm's adpcm_a_channel::clock() --------------------------------------------- */
static const uint16_t a_steps[49] = {
    16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173,
    190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282,
    1411, 1552 };
static const int8_t a_inc[8] = { -1, -1, -1, -1, 2, 5, 7, 9 };

typedef struct { int acc, step; } AState;
static inline int a_next(AState *s, int nib, bool commit)
{
    int delta = (2 * (nib & 7) + 1) * a_steps[s->step] / 8;
    if (nib & 8) delta = -delta;
    int acc = (s->acc + delta) & 0xFFF;
    int st = s->step + a_inc[nib & 7];
    st = st < 0 ? 0 : st > 48 ? 48 : st;
    if (commit) { s->acc = acc; s->step = st; }
    return (int16_t)(acc << 4);
}

size_t adpcma_decode(const uint8_t *src, size_t bytes, int16_t *out)
{
    AState s = { 0, 0 };
    for (size_t i = 0; i < bytes; i++) {
        out[i * 2]     = (int16_t)a_next(&s, src[i] >> 4, true);
        out[i * 2 + 1] = (int16_t)a_next(&s, src[i] & 15, true);
    }
    return bytes * 2;
}

/* greedy encoder with a one-nibble look-ahead: the 12-bit accumulator wraps, so a nibble that overshoots is
   much worse than one that falls short; the look-ahead keeps the step index from running away */
void adpcma_encode(const int16_t *in, size_t samples, uint8_t *dst, size_t dst_bytes)
{
    AState s = { 0, 0 };
    size_t n = dst_bytes * 2;
    for (size_t i = 0; i < n; i++) {
        int target = i < samples ? in[i] : 0;
        int target2 = i + 1 < samples ? in[i + 1] : 0;
        int best = 0; long long best_err = -1;
        for (int nib = 0; nib < 16; nib++) {
            AState t = s;
            int v = a_next(&t, nib, true);
            long long e = (long long)(v - target) * (v - target);
            long long e2 = -1;
            for (int nib2 = 0; nib2 < 16; nib2++) {
                AState u = t;
                int w = a_next(&u, nib2, false);
                long long x = (long long)(w - target2) * (w - target2);
                if (e2 < 0 || x < e2) e2 = x;
            }
            e += e2 / 2;
            if (best_err < 0 || e < best_err) { best_err = e; best = nib; }
        }
        a_next(&s, best, true);
        if (i & 1) dst[i / 2] = (uint8_t)(dst[i / 2] | best);
        else dst[i / 2] = (uint8_t)(best << 4);
    }
}

/* ---------- ADPCM-B (delta-T): ymfm's adpcm_b_channel ----------------------------------------------------- */
size_t adpcmb_decode(const uint8_t *src, size_t bytes, int16_t *out)
{
    static const int scale[8] = { 57, 57, 57, 57, 77, 102, 128, 153 };
    int acc = 0, delta = 127;
    for (size_t i = 0; i < bytes * 2; i++) {
        int d = (i & 1) ? src[i / 2] & 15 : src[i / 2] >> 4;
        int v = (2 * (d & 7) + 1) * delta / 8;
        acc += (d & 8) ? -v : v;
        acc = acc < -32768 ? -32768 : acc > 32767 ? 32767 : acc;
        delta = delta * scale[d & 7] / 64;
        delta = delta < 127 ? 127 : delta > 24576 ? 24576 : delta;
        out[i] = (int16_t)acc;
    }
    return bytes * 2;
}

/* ---------- WAV ------------------------------------------------------------------------------------------ */
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

bool wav_write(const char *path, const int16_t *s, size_t frames, int channels, int rate)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    uint32_t data = (uint32_t)(frames * channels * 2);
    uint8_t h[44];
    memcpy(h, "RIFF", 4); put32(h + 4, 36 + data); memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, 16); put16(h + 20, 1); put16(h + 22, (uint16_t)channels); put32(h + 24, (uint32_t)rate);
    put32(h + 28, (uint32_t)(rate * channels * 2)); put16(h + 32, (uint16_t)(channels * 2)); put16(h + 34, 16);
    memcpy(h + 36, "data", 4); put32(h + 40, data);
    bool ok = fwrite(h, 1, 44, f) == 44 && fwrite(s, 2, frames * channels, f) == frames * channels;
    fclose(f);
    return ok;
}

static uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

int16_t *wav_read_mono(const char *path, int rate, size_t *frames, char *err, size_t errn)
{
    *frames = 0;
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, errn, "cannot open %s", path); return NULL; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n < 44 || n > 256L * 1024 * 1024) { fclose(f); snprintf(err, errn, "not a WAV file"); return NULL; }
    uint8_t *b = malloc((size_t)n);
    size_t got = fread(b, 1, (size_t)n, f); fclose(f);
    if (got != (size_t)n || memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4)) { free(b); snprintf(err, errn, "not a WAV file"); return NULL; }
    int ch = 0, bits = 0, fmt = 0; uint32_t src_rate = 0; const uint8_t *data = NULL; uint32_t dlen = 0;
    for (long p = 12; p + 8 <= n;) {
        uint32_t len = get32(b + p + 4);
        if (p + 8 + (long)len > n) len = (uint32_t)(n - p - 8);
        if (!memcmp(b + p, "fmt ", 4) && len >= 16) {
            fmt = get16(b + p + 8); ch = get16(b + p + 10); src_rate = get32(b + p + 12); bits = get16(b + p + 22);
        } else if (!memcmp(b + p, "data", 4)) { data = b + p + 8; dlen = len; }
        p += 8 + len + (len & 1);
    }
    if (fmt != 1 || !data || ch < 1 || (bits != 8 && bits != 16) || !src_rate) {
        free(b); snprintf(err, errn, "only uncompressed 8- or 16-bit PCM WAV files are supported"); return NULL;
    }
    size_t in_frames = dlen / (size_t)(ch * bits / 8);
    float *mono = malloc((in_frames + 1) * sizeof *mono);
    for (size_t i = 0; i < in_frames; i++) {
        float s = 0;
        for (int c = 0; c < ch; c++) {
            if (bits == 16) s += (int16_t)get16(data + (i * ch + c) * 2);
            else s += (data[i * ch + c] - 128) * 256.0f;
        }
        mono[i] = s / ch;
    }
    mono[in_frames] = in_frames ? mono[in_frames - 1] : 0;
    free(b);
    size_t out_n = (size_t)((double)in_frames * rate / src_rate);
    int16_t *out = malloc((out_n + 1) * sizeof *out);
    for (size_t i = 0; i < out_n; i++) {
        double pos = (double)i * src_rate / rate;
        size_t k = (size_t)pos; double fr = pos - k;
        double v = mono[k] * (1 - fr) + mono[k + 1 < in_frames ? k + 1 : k] * fr;
        out[i] = (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
    }
    free(mono);
    *frames = out_n;
    return out;
}

bool png_write(const char *path, const uint32_t *argb, int w, int h)
{
    uint8_t *rgba = malloc((size_t)w * h * 4);
    for (int i = 0; i < w * h; i++) {
        rgba[i * 4] = (uint8_t)(argb[i] >> 16); rgba[i * 4 + 1] = (uint8_t)(argb[i] >> 8);
        rgba[i * 4 + 2] = (uint8_t)argb[i]; rgba[i * 4 + 3] = (uint8_t)(argb[i] >> 24);
    }
    size_t len = 0;
    void *png = tdefl_write_image_to_png_file_in_memory_ex(rgba, w, h, 4, &len, 6, MZ_FALSE);
    free(rgba);
    if (!png) return false;
    FILE *f = fopen(path, "wb");
    bool ok = f && fwrite(png, 1, len, f) == len;
    if (f) fclose(f);
    mz_free(png);
    return ok;
}

/* 8-bit indexed PNG (colour type 3) with a palette of `ncolors` ARGB entries: what art editors keep indexed */
bool png_write_indexed(const char *path, const uint8_t *idx, int w, int h, const uint32_t *pal, int ncolors)
{
    size_t rawn = (size_t)(w + 1) * h;
    uint8_t *raw = malloc(rawn);
    for (int y = 0; y < h; y++) { raw[(size_t)y * (w + 1)] = 0; memcpy(raw + (size_t)y * (w + 1) + 1, idx + (size_t)y * w, (size_t)w); }
    mz_ulong zn = mz_compressBound((mz_ulong)rawn);
    uint8_t *z = malloc(zn);
    if (mz_compress2(z, &zn, raw, (mz_ulong)rawn, 9) != MZ_OK) { free(raw); free(z); return false; }
    free(raw);
    FILE *f = fopen(path, "wb");
    if (!f) { free(z); return false; }
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    uint8_t hd[13] = { 0 };
    wr32(hd, (uint32_t)w); wr32(hd + 4, (uint32_t)h); hd[8] = 8; hd[9] = 3;
    uint8_t plte[768];
    for (int i = 0; i < ncolors; i++) { plte[i * 3] = (uint8_t)(pal[i] >> 16); plte[i * 3 + 1] = (uint8_t)(pal[i] >> 8); plte[i * 3 + 2] = (uint8_t)pal[i]; }
    const struct { const char *t; const uint8_t *d; uint32_t n; } ch[] = {
        { "IHDR", hd, 13 }, { "PLTE", plte, (uint32_t)ncolors * 3 }, { "IDAT", z, (uint32_t)zn }, { "IEND", NULL, 0 } };
    for (int k = 0; k < 4; k++) {
        uint8_t b4[4];
        wr32(b4, ch[k].n); fwrite(b4, 1, 4, f);
        fwrite(ch[k].t, 1, 4, f);
        if (ch[k].n) fwrite(ch[k].d, 1, ch[k].n, f);
        mz_ulong crc = mz_crc32(MZ_CRC32_INIT, (const uint8_t *)ch[k].t, 4);
        if (ch[k].n) crc = mz_crc32(crc, ch[k].d, ch[k].n);
        wr32(b4, (uint32_t)crc); fwrite(b4, 1, 4, f);
    }
    fclose(f);
    free(z);
    return true;
}
