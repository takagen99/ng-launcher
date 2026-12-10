/* KOF Studio: sound browser. The game's own Z80 driver plays every command code 0..255 in sound-only mode
 * (studio_sound_frame); a hook on the YM2610 registers records which V-ROM samples each code starts. */
#include "studio.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SAMPLES 4096
static SoundInfo info[256];
static SampleRef samples[MAX_SAMPLES];
static int nsamples;
static char snap_path[1100];
static bool prepared;
static int cur_code = -1;     /* code whose key-ons are being recorded, -1 = none */

/* shadow of the sample address registers */
static uint8_t a_reg[0x30];   /* port B: ADPCM-A */
static uint8_t b_reg[0x20];   /* port A $10-$1F: ADPCM-B */

static int sample_index(uint32_t start, uint32_t end, uint8_t type, uint16_t deltan)
{
    for (int i = 0; i < nsamples; i++)
        if (samples[i].start == start && samples[i].end == end && samples[i].type == type) return i;
    if (nsamples >= MAX_SAMPLES) return -1;
    samples[nsamples] = (SampleRef){ start, end, type, deltan };
    return nsamples++;
}

static void note_sample(int idx)
{
    if (idx < 0 || cur_code < 0) return;
    SoundInfo *s = &info[cur_code];
    for (int i = 0; i < s->nsamples; i++) if (s->samples[i] == idx) return;
    if (s->nsamples < 16) s->samples[s->nsamples++] = idx;
}

static void ym_hook(int part, uint8_t reg, uint8_t val)
{
    static FILE *raw; static int tried;     /* investigation: NGL_YM_LOG=file logs every register write with the code */
    if (!tried) { tried = 1; if (getenv("NGL_YM_LOG")) raw = fopen(getenv("NGL_YM_LOG"), "w"); }
    if (raw) fprintf(raw, "%02X %d %02X %02X%c", cur_code & 0xFF, part, reg, val, 10);
    if (part == 1) {
        if (reg < 0x30) a_reg[reg] = val;
        if (reg == 0x00 && !(val & 0x80))              /* key on: bit n = channel n */
            for (int ch = 0; ch < 6; ch++)
                if (val & (1 << ch)) {
                    uint32_t st = (uint32_t)(a_reg[0x18 + ch] << 8 | a_reg[0x10 + ch]) << 8;
                    uint32_t en = ((uint32_t)(a_reg[0x28 + ch] << 8 | a_reg[0x20 + ch]) + 1) << 8;
                    if (en > st) note_sample(sample_index(st, en, 0, 0));
                }
    } else if (reg >= 0x10 && reg < 0x20) {
        b_reg[reg - 0x10] = val;
        if (reg == 0x10 && (val & 0x80)) {             /* ADPCM-B start */
            uint32_t st = (uint32_t)(b_reg[3] << 8 | b_reg[2]) << 8;
            uint32_t en = ((uint32_t)(b_reg[5] << 8 | b_reg[4]) + 1) << 8;
            uint16_t dn = (uint16_t)(b_reg[0xA] << 8 | b_reg[9]);
            if (en > st) note_sample(sample_index(st, en, 1, dn));
        }
    }
}

bool snd_prepared(void) { return prepared; }
void snd_invalidate(void) { prepared = false; cur_code = -1; }
SoundInfo *snd_info(int code) { return code >= 0 && code < 256 ? &info[code] : NULL; }
int snd_sample_count(void) { return nsamples; }
SampleRef *snd_sample(int i) { return i >= 0 && i < nsamples ? &samples[i] : NULL; }

/* boot without input until the driver has run its start-up and the game has not started any music yet
   (KOF98: set-up commands 03 01 03 07 by frame 9, intro music at frame 12); NGL_STUDIO_SNAP_FRAME overrides the frame */
bool snd_prepare(void)
{
    if (prepared) return true;
    for (int i = 0; i < 256; i++) info[i].code = i;
    snprintf(snap_path, sizeof snap_path, "%s/sound.state", studio_work_dir());
    int frames = getenv("NGL_STUDIO_SNAP_FRAME") ? atoi(getenv("NGL_STUDIO_SNAP_FRAME")) : 11;
    studio_reset();
    for (int f = 0; f < frames; f++) studio_frame(0, 0, 0);
    int16_t tmp[4096 * 2];
    while (sound_fetch(tmp, 4096) > 0) {}
    if (!studio_save_state(snap_path)) return false;
    studio_set_ym_hook(ym_hook);
    prepared = true;
    return true;
}

void snd_play(int code)
{
    if (!snd_prepare()) return;
    studio_load_state(snap_path);
    int16_t tmp[4096 * 2];
    while (sound_fetch(tmp, 4096) > 0) {}
    memset(a_reg, 0, sizeof a_reg); memset(b_reg, 0, sizeof b_reg);
    cur_code = code;
    sound_write_cmd((uint8_t)code);
}

void snd_stop(void) { cur_code = -1; if (prepared) studio_load_state(snap_path); }

int snd_render(int16_t *out, int max_frames)
{
    int n = 0;
    while (n < max_frames) {
        int got = sound_fetch(out + n * 2, max_frames - n);
        if (got > 0) { n += got; continue; }
        studio_sound_frame();
    }
    return n;
}

bool snd_scan_begin(void)
{
    if (!snd_prepare()) return false;
    nsamples = 0;
    return true;
}

bool snd_scan_end(void)
{
    cur_code = -1;
    snd_stop();
    return snd_save_index();
}

bool snd_scan(float seconds, void (*progress)(int code, void *u), void *u)
{
    if (!snd_scan_begin()) return false;
    for (int code = 0; code < 256; code++) {
        if (progress) progress(code, u);
        snd_scan_code(code, seconds);
    }
    return snd_scan_end();
}

/* plays one code and measures it: silent, a sound effect (ends within the scan) or music (still playing) */
void snd_scan_code(int code, float seconds)
{
    const int chunk = 44100 / 20;                 /* 50 ms windows */
    int16_t buf[(44100 / 20) * 2];
    {
        SoundInfo *s = &info[code];
        char label[48]; memcpy(label, s->label, sizeof label);
        memset(s, 0, sizeof *s);
        s->code = code; memcpy(s->label, label, sizeof label);
        snd_play(code);
        int windows = (int)(seconds * 20), last_loud = -1, quiet_run = 0;
        float peak = 0;
        for (int w = 0; w < windows; w++) {
            snd_render(buf, chunk);
            double sum = 0; int pk = 0;
            for (int i = 0; i < chunk * 2; i++) { int v = abs(buf[i]); sum += (double)v * v; if (v > pk) pk = v; }
            double rms = sqrt(sum / (chunk * 2));
            if (pk / 32768.0f > peak) peak = pk / 32768.0f;
            if (rms > 40) { last_loud = w; quiet_run = 0; }
            else if (last_loud >= 0 && ++quiet_run >= 40) break;   /* 2 s of silence after the sound */
            else if (last_loud < 0 && w >= 30) break;              /* nothing within 1.5 s */
        }
        s->peak = peak;
        if (last_loud < 0) { s->kind = SND_SILENT; s->seconds = 0; }
        else {
            s->seconds = (last_loud + 1) / 20.0f;
            s->kind = last_loud >= windows - 2 ? SND_MUSIC : SND_SFX;
        }
    }
    cur_code = -1;
}

int16_t *snd_sample_pcm(int i, size_t *frames, int *rate)
{
    SampleRef *r = snd_sample(i);
    *frames = 0;
    if (!r) return NULL;
    const uint8_t *src = r->type ? ng->vromb : ng->vroma;
    uint32_t size = r->type ? ng->vromb_size : ng->vroma_size;
    if (r->start >= size) return NULL;
    uint32_t end = r->end > size ? size : r->end;
    int16_t *out = malloc((size_t)(end - r->start) * 2 * sizeof *out);
    if (r->type == 0) { *frames = adpcma_decode(src + r->start, end - r->start, out); *rate = ADPCMA_RATE; }
    else {
        *frames = adpcmb_decode(src + r->start, end - r->start, out);
        *rate = (int)(YM_CLOCK / 144.0 * (r->deltan ? r->deltan : 0x8000) / 65536.0);
    }
    return out;
}

bool snd_sample_replace(int i, const char *wav_path, char *err, size_t errn)
{
    SampleRef *r = snd_sample(i);
    if (!r) { snprintf(err, errn, "no such sample"); return false; }
    if (r->type != 0) { snprintf(err, errn, "only ADPCM-A samples can be replaced so far"); return false; }
    size_t n;
    int16_t *pcm = wav_read_mono(wav_path, ADPCMA_RATE, &n, err, errn);
    if (!pcm) return false;
    uint32_t bytes = r->end - r->start;
    if (n > bytes * 2) snprintf(err, errn, "note: the new sound is %.2f s, the slot holds %.2f s - it was cut",
                                (double)n / ADPCMA_RATE, bytes * 2.0 / ADPCMA_RATE);
    else err[0] = 0;
    adpcma_encode(pcm, n, ng->vroma + r->start, bytes);
    free(pcm);
    return true;
}

bool snd_export_wav(int code, float seconds, const char *path)
{
    int frames = (int)(seconds * 44100);
    int16_t *buf = malloc((size_t)frames * 2 * sizeof *buf);
    int saved = cur_code; cur_code = -1;          /* exporting does not change the scan */
    snd_play(code);
    cur_code = -1;
    snd_render(buf, frames);
    bool ok = wav_write(path, buf, (size_t)frames, 2, 44100);
    free(buf);
    cur_code = saved;
    snd_stop();
    return ok;
}

/* index file: the scan result and the user's labels, per game */
bool snd_save_index(void)
{
    char p[1100]; snprintf(p, sizeof p, "%s/sounds.txt", studio_work_dir());
    FILE *f = fopen(p, "w");
    if (!f) return false;
    fprintf(f, "# KOF Studio sound index v1\n");
    for (int i = 0; i < nsamples; i++)
        fprintf(f, "S %d %u %u %u\n", samples[i].type, samples[i].start, samples[i].end, samples[i].deltan);
    for (int c = 0; c < 256; c++) {
        SoundInfo *s = &info[c];
        fprintf(f, "C %d %d %.3f %.4f %d", c, s->kind, s->seconds, s->peak, s->nsamples);
        for (int k = 0; k < s->nsamples; k++) fprintf(f, " %d", s->samples[k]);
        fprintf(f, " |%s\n", s->label);
    }
    fclose(f);
    return true;
}

bool snd_load_index(void)
{
    char p[1100]; snprintf(p, sizeof p, "%s/sounds.txt", studio_work_dir());
    FILE *f = fopen(p, "r");
    if (!f) return false;
    char line[512];
    nsamples = 0;
    for (int i = 0; i < 256; i++) { memset(&info[i], 0, sizeof info[i]); info[i].code = i; }
    while (fgets(line, sizeof line, f)) {
        if (line[0] == 'S' && nsamples < MAX_SAMPLES) {
            int t; unsigned st, en, dn;
            if (sscanf(line + 2, "%d %u %u %u", &t, &st, &en, &dn) == 4)
                samples[nsamples++] = (SampleRef){ st, en, (uint8_t)t, (uint16_t)dn };
        } else if (line[0] == 'C') {
            int c, kind, n, off = 0; float sec, pk;
            if (sscanf(line + 2, "%d %d %f %f %d%n", &c, &kind, &sec, &pk, &n, &off) < 5 || c < 0 || c > 255) continue;
            SoundInfo *s = &info[c];
            s->kind = kind; s->seconds = sec; s->peak = pk;
            const char *q = line + 2 + off;
            for (int k = 0; k < n && k < 16; k++) {
                int v, used; if (sscanf(q, "%d%n", &v, &used) != 1) break;
                s->samples[s->nsamples++] = v; q += used;
            }
            const char *bar = strchr(q, '|');
            if (bar) { snprintf(s->label, sizeof s->label, "%s", bar + 1); s->label[strcspn(s->label, "\r\n")] = 0; }
        }
    }
    fclose(f);
    return true;
}
