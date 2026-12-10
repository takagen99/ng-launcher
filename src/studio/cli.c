/* KOF Studio: command line actions (scripting and tests). Returns -1 when no action was given (start the GUI). */
#include "studio.h"
#include "m68k.h"
#include "kof98.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static void scan_progress(int code, void *u) { (void)u; if (code % 32 == 0) fprintf(stderr, "scan: code %02x\n", code); }

static const char *kind_name(int k)
{
    static const char *n[] = { "?", "silent", "sfx", "music", "system" };
    return k >= 0 && k <= 4 ? n[k] : "?";
}

/* tiles first..first+count-1 in rows of 32, grey ramp or a palette from a RAM dump (.pal of --dump) */
static bool export_tiles(uint32_t first, uint32_t count, const char *path)
{
    const int per_row = 32;
    int rows = (int)((count + per_row - 1) / per_row);
    int w = per_row * 16, h = rows * 16;
    uint32_t *img = calloc((size_t)w * h, sizeof *img);
    uint8_t px[256];
    for (uint32_t t = 0; t < count; t++) {
        tile_decode(first + t, px);
        int ox = (int)(t % per_row) * 16, oy = (int)(t / per_row) * 16;
        for (int i = 0; i < 256; i++) {
            int v = px[i] * 17;
            img[(oy + i / 16) * w + ox + i % 16] = px[i] ? 0xFF000000u | (uint32_t)v << 16 | (uint32_t)v << 8 | (uint32_t)v : 0xFF203040u;
        }
    }
    bool ok = png_write(path, img, w, h);
    free(img);
    return ok;
}

int studio_cli(int argc, char **argv)
{
    const char *set = NULL;
    bool action = false;
    for (int i = 1; i < argc; i++)
        if (argv[i][0] != '-') { set = argv[i]; break; }
    for (int i = 1; i < argc; i++)
        if (!strncmp(argv[i], "--scan-sounds", 13) || !strncmp(argv[i], "--export-", 9) || !strcmp(argv[i], "--shot") ||
            !strcmp(argv[i], "--list-sounds") || !strcmp(argv[i], "--trace") || !strcmp(argv[i], "--disasm") || !strcmp(argv[i], "--pal-find") || !strcmp(argv[i], "--k98") || !strcmp(argv[i], "--art-template") || !strcmp(argv[i], "--extract-portraits") || !strcmp(argv[i], "--snd-seq") || !strcmp(argv[i], "--watch-writes") || !strcmp(argv[i], "--sample-test") || !strcmp(argv[i], "--mod-test"))
            action = true;
    if (!action) return -1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--widescreen")) studio_set_width(widescreen_width_setting(2));
        else if (!strcmp(argv[i], "--width") && i + 1 < argc) studio_set_width(atoi(argv[i + 1]));
    }
    if (!set || !studio_open(set)) { fprintf(stderr, "%s\n", set ? studio_error() : "usage: kof-studio <set.zip> [actions]"); return 1; }
    fprintf(stderr, "studio: %s, work folder %s\n", studio_set_name(), studio_work_dir());

    bool shot_first = true;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : "";
        if (!strcmp(a, "--watch-writes")) {          /* --watch-writes LO-HI:FROM-TO:file.txt (hex addresses) */
            unsigned lo, hi; unsigned long long f0, f1; char path[600];
            if (sscanf(v, "%x-%x:%llu-%llu:%599s", &lo, &hi, &f0, &f1, path) == 5)
                fprintf(stderr, "write watch %06x-%06x frames %llu-%llu -> %s: %s\n", lo, hi, f0, f1, path,
                        studio_watch_writes(path, lo, hi, f0, f1) ? "ok" : "failed");
            i++;
        } else if (!strcmp(a, "--snd-seq")) {                /* --snd-seq CODE@FRAME,CODE@FRAME... : loudness per second */
            snd_prepare();
            snd_play(0);
            int codes[16], at[16], n = 0;
            for (const char *q = v; *q && n < 16;) {
                unsigned c, f; int used = 0;
                if (sscanf(q, "%x@%u%n", &c, &f, &used) != 2) break;
                codes[n] = (int)c; at[n] = (int)f; n++;
                q += used; if (*q == ',') q++;
            }
            int16_t buf[735 * 2];
            for (int f = 0, sec = 0; f < 600; f++) {
                for (int k = 0; k < n; k++) if (at[k] == f) sound_write_cmd((uint8_t)codes[k]);
                static double acc; static int cnt;
                int got = snd_render(buf, 735);
                for (int i = 0; i < got * 2; i++) acc += (double)buf[i] * buf[i];
                cnt += got * 2;
                if (f % 60 == 59) { fprintf(stderr, "second %d: rms %.0f", sec++, sqrt(acc / cnt)); fputc(10, stderr); acc = 0; cnt = 0; }
            }
            i++;
        } else if (!strcmp(a, "--extract-portraits")) {      /* --extract-portraits BASE_SCRIPT:DIR[:FIRST-LAST] */
            char scr[600] = "", dir[600] = ""; int f0 = 0, f1 = 0x28;
            const char *c1 = strchr(v + 2, ':');                     /* skip a drive letter's colon */
            if (c1) {
                snprintf(scr, sizeof scr, "%.*s", (int)(c1 - v), v);
                const char *c2 = strchr(c1 + 3, ':');
                if (c2) { snprintf(dir, sizeof dir, "%.*s", (int)(c2 - c1 - 1), c1 + 1); sscanf(c2 + 1, "%x-%x", &f0, &f1); }
                else snprintf(dir, sizeof dir, "%s", c1 + 1);
                int n = studio_extract_portraits(scr, dir, f0, f1);
                fprintf(stderr, "portraits saved: %d", n); fputc(10, stderr);
            }
            i++;
        } else if (!strcmp(a, "--art-template")) {           /* --art-template DIR (after --shot, with --widescreen) */
            char msg[2048];
            int n = studio_art_templates(v, msg, sizeof msg);
            fprintf(stderr, "art templates: %d written: %s", n, msg);
            fputc(10, stderr);
            i++;
        } else if (!strcmp(a, "--k98")) {                    /* --k98 CHAR:ANIM:sheet.png (hex anim): steps + frames */
            int c; unsigned an; char path[600];
            if (sscanf(v, "%d:%x:%599s", &c, &an, path) == 3) {
                if (!k98_open()) { fprintf(stderr, "not a KOF98 program\n"); return 1; }
                K98Step st[256];
                int n = k98_steps(c, (int)an, st, 256);
                printf("character %d of %d, animation %02x of %d: script at %06x, %d steps\n", c, k98_char_count(), an, k98_anim_count(c), k98_script(c, (int)an), n);
                int shown = 0;
                for (int k = 0; k < n; k++) {
                    printf("  %06x %-6s %02x %02x %02x %02x %02x %02x", st[k].rom, k98_op_name(st[k].b[0]), st[k].b[0], st[k].b[1], st[k].b[2], st[k].b[3], st[k].b[4], st[k].b[5]);
                    if (!(st[k].b[0] & 0x80)) {
                        K98Graphic g; K98Frame f;
                        k98_graphic(c, k98_step_graphic(&st[k]), &g);
                        bool ok = k98_frame(c, g.frame, &f);
                        printf("  %d frames, graphic %d: frame %03x at %d,%d map format %d %dx%d pal %02x%s", k98_step_frames(&st[k]), k98_step_graphic(&st[k]), g.frame, g.x, g.y, f.format, f.cols, f.rows, f.pal, ok ? "" : " (format not decoded)");
                        shown++;
                    } else if (st[k].b[0] == 0xFD)
                        printf("  slot %d type %02x centre %d,%d half %dx%d", k98_box_slot(&st[k]), k98_box_type(&st[k]), (int8_t)st[k].b[2], (int8_t)st[k].b[3], st[k].b[4], st[k].b[5]);
                    printf("\n");
                }
                /* sheet: one 192x160 cell per shown frame, origin at (96, 150), art facing left; boxes of the
                   preceding box steps (red attack, blue body) */
                const int CW = 192, CH = 160;
                int cells = shown ? shown : 1;
                uint32_t *img = malloc((size_t)CW * cells * CH * 4);
                for (int i = 0; i < CW * cells * CH; i++) img[i] = 0xFF202830u;
                int boxes[4][4] = { { 0 } }; bool have[4] = { 0 };
                int cell = 0;
                for (int k = 0; k < n; k++) {
                    if (st[k].b[0] == 0xFD) { int sl = k98_box_slot(&st[k]); boxes[sl][0] = (int8_t)st[k].b[2]; boxes[sl][1] = (int8_t)st[k].b[3]; boxes[sl][2] = st[k].b[4]; boxes[sl][3] = st[k].b[5]; have[sl] = true; }
                    if (st[k].b[0] & 0x80) continue;
                    K98Graphic g; K98Frame f;
                    k98_graphic(c, k98_step_graphic(&st[k]), &g);
                    k98_frame(c, g.frame, &f);
                    uint32_t *tmp = malloc((size_t)CW * CH * 4);
                    for (int i = 0; i < CW * CH; i++) tmp[i] = 0xFF202830u;
                    k98_draw(&f, &g, ng->pal[ng->pal_bank], tmp, CW, CH, 96, 150, false);
                    for (int sl = 0; sl < 4; sl++) if (have[sl]) {
                        uint32_t col = sl ? 0xFF4080FFu : 0xFFFF3030u;
                        int x0 = 96 + boxes[sl][0] - boxes[sl][2], x1 = 96 + boxes[sl][0] + boxes[sl][2];
                        int y0 = 150 + boxes[sl][1] - boxes[sl][3], y1 = 150 + boxes[sl][1] + boxes[sl][3];
                        for (int x = x0; x <= x1; x++) for (int y = y0; y <= y1; y += (y == y0 ? (y1 - y0 ? y1 - y0 : 1) : 1))
                            if (x >= 0 && x < CW && y >= 0 && y < CH && (y == y0 || y == y1 || x == x0 || x == x1)) tmp[y * CW + x] = col;
                    }
                    for (int y = 0; y < CH; y++) memcpy(img + (size_t)y * CW * cells + cell * CW, tmp + y * CW, CW * 4);
                    free(tmp); cell++;
                }
                printf("sheet -> %s: %s\n", path, png_write(path, img, CW * cells, CH) ? "ok" : "failed");
                free(img);
            }
            i++;
        } else if (!strcmp(a, "--export-adpcm")) {           /* --export-adpcm START:END:file.wav (hex, V-ROM A) */
            unsigned st, en; char path[600];
            if (sscanf(v, "%x:%x:%599s", &st, &en, path) == 3 && en > st && en <= ng->vroma_size) {
                size_t bytes = en - st;
                int16_t *pcm = malloc(bytes * 2 * sizeof *pcm);
                size_t n = pcm ? adpcma_decode(ng->vroma + st, bytes, pcm) : 0;
                fprintf(stderr, "adpcm %06x-%06x -> %s: %s\n", st, en, path, pcm && wav_write(path, pcm, n, 1, 18518) ? "ok" : "failed");
                free(pcm);
            }
            i++;
        } else if (!strcmp(a, "--pal-find")) {               /* --pal-find (after --shot): each palette in use, found in the P-ROM */
            const uint16_t *pal = ng->pal[ng->pal_bank];
            for (int p = 0; p < 256; p++) {
                int nz = 0;
                for (int c = 1; c < 16; c++) nz += pal[p * 16 + c] != pal[p * 16 + 1];
                if (nz < 3) continue;                        /* empty or one colour */
                uint8_t want[32];
                for (int c = 0; c < 16; c++) { want[c * 2] = (uint8_t)(pal[p * 16 + c] >> 8); want[c * 2 + 1] = (uint8_t)pal[p * 16 + c]; }
                printf("palette %02X:", p);
                int hits = 0;
                for (uint32_t a2 = 0; a2 + 32 <= ng->prom_size && hits < 6; a2 += 2)
                    if (!memcmp(ng->prom + a2 + 2, want + 2, 30)) { printf(" %06X", a2); hits++; }   /* (colour 0 may differ) */
                printf(hits ? "\n" : " -\n");
            }
            continue;
        } else if (!strcmp(a, "--disasm")) {                 /* --disasm START:COUNT (68000 addresses, bank 0 mapped) */
            unsigned st, cnt;
            if (sscanf(v, "%x:%u", &st, &cnt) == 2) {
                char buf[256];
                for (unsigned k = 0; k < cnt; k++) {
                    unsigned len = m68k_disassemble(buf, st, M68K_CPU_TYPE_68000);
                    printf("%06x: ", st);
                    for (unsigned b = 0; b < 10; b++) printf(b < len ? "%02x" : "  ", b < len ? bus_read8(st + b) : 0);
                    printf("  %s\n", buf);
                    st += len ? len : 2;
                }
            }
            i++;
        } else if (!strcmp(a, "--bank")) { cart_set_bank((uint32_t)atoi(v)); i++; }
        else if (!strcmp(a, "--script")) { if (!studio_script_load(v)) fprintf(stderr, "cannot open %s\n", v); i++; }
        else if (!strcmp(a, "--trace")) {             /* --trace PREFIX:FROM:TO (after --script) */
            char pre[600]; unsigned long long f0, f1;
            const char *c2 = strrchr(v, ':'), *c1 = c2 ? c2 - 1 : NULL;
            while (c1 && c1 > v && *c1 != ':') c1--;
            if (c1 && c1 > v && sscanf(c1 + 1, "%llu:%llu", &f0, &f1) == 2) {
                snprintf(pre, sizeof pre, "%.*s", (int)(c1 - v), v);
                fprintf(stderr, "trace %s frames %llu-%llu: %s\n", pre, f0, f1, studio_trace(pre, f0, f1) ? "ok" : "failed");
            }
            i++;
        } else if (!strcmp(a, "--scan-sounds")) {            /* --scan-sounds SECONDS */
            float sec = (float)atof(v); i++;
            if (!snd_scan(sec > 0 ? sec : 8, scan_progress, NULL)) { fprintf(stderr, "scan failed\n"); return 1; }
            fprintf(stderr, "scan: done, %d samples found\n", snd_sample_count());
        } else if (!strcmp(a, "--list-sounds")) {
            if (!snd_load_index()) { fprintf(stderr, "no sound index yet: run --scan-sounds first\n"); return 1; }
            int counts[5] = { 0 };
            for (int c = 0; c < 256; c++) {
                SoundInfo *s = snd_info(c);
                counts[s->kind]++;
                if (s->kind == SND_SILENT) continue;
                printf("%02x %-6s %6.2fs peak %.2f  samples:", c, kind_name(s->kind), s->seconds, s->peak);
                for (int k = 0; k < s->nsamples; k++) printf(" %d", s->samples[k]);
                printf("\n");
            }
            printf("music %d, sfx %d, silent %d, samples %d\n", counts[SND_MUSIC], counts[SND_SFX], counts[SND_SILENT], snd_sample_count());
        } else if (!strcmp(a, "--export-sound")) {    /* --export-sound CODE:SECONDS:file.wav */
            unsigned code; float sec; char path[600];
            if (sscanf(v, "%x:%f:%599s", &code, &sec, path) == 3) {
                bool ok = snd_export_wav((int)code, sec, path);
                fprintf(stderr, "export sound %02x -> %s: %s\n", code, path, ok ? "ok" : "failed");
            }
            i++;
        } else if (!strcmp(a, "--export-sample")) {   /* --export-sample INDEX:file.wav */
            int idx; char path[600];
            snd_load_index();
            if (sscanf(v, "%d:%599s", &idx, path) == 2) {
                size_t n; int rate;
                int16_t *pcm = snd_sample_pcm(idx, &n, &rate);
                bool ok = pcm && wav_write(path, pcm, n, 1, rate);
                free(pcm);
                fprintf(stderr, "export sample %d (%zu frames @ %d Hz) -> %s: %s\n", idx, n, rate, path, ok ? "ok" : "failed");
            }
            i++;
        } else if (!strcmp(a, "--export-tiles")) {    /* --export-tiles FIRST:COUNT:file.png (hex first) */
            unsigned first, count; char path[600];
            if (sscanf(v, "%x:%u:%599s", &first, &count, path) == 3)
                fprintf(stderr, "export tiles %x+%u -> %s: %s (of %u tiles)\n", first, count, path,
                        export_tiles(first, count, path) ? "ok" : "failed", studio_tile_count());
            i++;
        } else if (!strcmp(a, "--shot")) {            /* --shot FRAME:file.png: run the game from power-on */
            unsigned frame; char path[600];
            if (sscanf(v, "%u:%599s", &frame, path) == 2) {
                /* shots in one run from power-on, input from --script */
                if (frame < ng->frame || shot_first) { studio_reset(); shot_first = false; }
                while (ng->frame < frame) {
                    uint8_t p1 = 0, p2 = 0, st = 0;
                    studio_script_input(&p1, &p2, &st);
                    studio_frame(p1, p2, st);
                }
                int hw, hh;           /* an HD picture on the screen: the composed, larger frame */
                const uint32_t *hd = hd_compose(studio_framebuffer(), studio_screen_width(), SCREEN_H, &hw, &hh);
                bool ok = hd ? png_write(path, hd, hw, hh) : png_write(path, studio_framebuffer(), studio_screen_width(), SCREEN_H);
                fprintf(stderr, "shot frame %u -> %s: %s%s\n", frame, path, ok ? "ok" : "failed", hd ? " (with the HD picture)" : "");
            }
            i++;
        } else if (!strcmp(a, "--sample-test")) {     /* ADPCM-A round trip on sample INDEX: encode(decode(x)) */
            int idx = atoi(v); i++;
            snd_load_index();
            SampleRef *r = snd_sample(idx);
            if (!r || r->type) { fprintf(stderr, "sample %d is not ADPCM-A\n", idx); return 1; }
            size_t n; int rate;
            int16_t *pcm = snd_sample_pcm(idx, &n, &rate);
            uint32_t bytes = r->end - r->start;
            uint8_t *enc = malloc(bytes);
            adpcma_encode(pcm, n, enc, bytes);
            int16_t *dec = malloc(n * sizeof *dec);
            adpcma_decode(enc, bytes, dec);
            double se = 0, sp = 0;
            for (size_t k = 0; k < n; k++) { double d = dec[k] - pcm[k]; se += d * d; sp += (double)pcm[k] * pcm[k]; }
            fprintf(stderr, "sample %d: %zu samples, re-encode SNR %.1f dB\n", idx, n, se > 0 ? 10 * log10(sp / se) : 99.0);
            free(pcm); free(enc); free(dec);
        } else if (!strcmp(a, "--mod-test")) {        /* edit a tile, save a mod, revert, apply, compare */
            char path[700], msg[256];
            snprintf(path, sizeof path, "%s/test.kofmod", studio_work_dir());
            uint8_t px[256], back[256];
            tile_decode(0x100, px);
            for (int k = 0; k < 256; k++) px[k] = (uint8_t)((px[k] + 1) & 15);
            tile_encode(0x100, px);
            if (!mod_save(path, msg, sizeof msg)) { fprintf(stderr, "%s\n", msg); return 1; }
            fprintf(stderr, "mod save: %s\n", msg);
            mod_revert(REG_C, 0x100 * TILE_BYTES, TILE_BYTES);
            if (!mod_apply_file(path, msg, sizeof msg)) { fprintf(stderr, "%s\n", msg); return 1; }
            tile_decode(0x100, back);
            fprintf(stderr, "mod apply: %s, tile round trip %s\n", msg, memcmp(px, back, 256) ? "FAILED" : "ok");
            mod_revert(REG_C, 0x100 * TILE_BYTES, TILE_BYTES);
        }
    }
    return 0;
}
