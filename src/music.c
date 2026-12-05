/* STUDIO: music replacement. A music command the game sends to its sound driver can be replaced by an MP3 file:
 * <exe dir>/music/<game>/<code>.mp3, the code in hex (KOF Studio's Sounds tab puts them there). The driver gets
 * the stop-music command instead, so the original track stops while sound effects go on, and the MP3 plays,
 * looping, mixed into the output. Any other music command, a stop or a reset stops it; a fade fades it.
 * The driver commands are KOF98's (found with kof-studio --snd-seq): $20 stops the music and keeps the effects,
 * $05 and $0A fade, $03 resets the driver, $21-$5F are music. MP3 decoding: dr_mp3 (public domain / MIT-0). */
#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO_FILENAME_W
#include "dr_mp3.h"
#include "ngcd.h"
#include "platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

static char music_dir[1100];
static bool has[256];
static drmp3 mp3;
static bool playing, opened;
static int cur_code = -1;
static float volume = 1.0f, fade_step;
static double src_pos;                 /* position in the MP3's frames, for resampling to 44.1 kHz */
static float carry[2][2];              /* the two source frames around src_pos */
static bool carry_ok;

enum { CMD_RESET = 0x03, CMD_FADE = 0x05, CMD_FADE2 = 0x0A, CMD_STOP = 0x20, MUSIC_FIRST = 0x21, MUSIC_LAST = 0x5F };

static void music_close(void)
{
    if (opened) drmp3_uninit(&mp3);
    opened = playing = false; cur_code = -1; carry_ok = false;
}

void music_rescan(void)
{
    for (int c = 0; c < 256; c++) {
        char p[1200];
        snprintf(p, sizeof p, "%s/%02X.mp3", music_dir, c);
        FILE *f = fopen(p, "rb");
        has[c] = f != NULL;
        if (f) fclose(f);
    }
}

const char *music_folder(void) { return music_dir; }
bool music_has(int code) { return code >= 0 && code < 256 && has[code]; }
int  music_playing(void) { return playing ? cur_code : -1; }

/* <exe>/music/<game>: the set name without a version letter after its number (kof98h and kof98 share kof98) */
void music_setup(const char *set)
{
    music_close();
    char name[128];
    snprintf(name, sizeof name, "%s", set);
    size_t l = strlen(name);
    while (l > 1 && isalpha((unsigned char)name[l - 1]) && isdigit((unsigned char)name[l - 2])) name[--l] = 0;
    snprintf(music_dir, sizeof music_dir, "%s/music/%s", plat_exe_dir(), name);
    music_rescan();
}

static bool music_start(int code)
{
    music_close();
    char p[1200];
    snprintf(p, sizeof p, "%s/%02X.mp3", music_dir, code);
    if (!drmp3_init_file(&mp3, p, NULL)) { port_log("music: cannot read %s\n", p); return false; }
    opened = playing = true; cur_code = code; volume = 1.0f; fade_step = 0; src_pos = 0; carry_ok = false;
    return true;
}

/* the command the driver should get instead of cmd */
uint8_t music_command(uint8_t cmd)
{
    if (has[cmd] && music_start(cmd)) return CMD_STOP;
    if (cmd == CMD_RESET || cmd == CMD_STOP || (cmd >= MUSIC_FIRST && cmd <= MUSIC_LAST)) music_close();
    else if ((cmd == CMD_FADE || cmd == CMD_FADE2) && playing) fade_step = 1.0f / (44100 * 2);   /* 2 s */
    return cmd;
}

static bool next_frame(float out[2])
{
    float f[2];
    for (int tries = 0; tries < 2; tries++) {
        if (drmp3_read_pcm_frames_f32(&mp3, 1, f) == 1) {
            if (mp3.channels == 1) f[1] = f[0];
            out[0] = f[0]; out[1] = f[1];
            return true;
        }
        drmp3_seek_to_pcm_frame(&mp3, 0);   /* loop */
    }
    return false;
}

/* adds the MP3 to 44.1 kHz stereo output */
void music_mix(int16_t *out, int frames)
{
    if (!playing) return;
    double step = (double)mp3.sampleRate / 44100.0;
    if (!carry_ok) {
        if (!next_frame(carry[0]) || !next_frame(carry[1])) { music_close(); return; }
        carry_ok = true; src_pos = 0;
    }
    for (int i = 0; i < frames; i++) {
        while (src_pos >= 1.0) {
            carry[0][0] = carry[1][0]; carry[0][1] = carry[1][1];
            if (!next_frame(carry[1])) { music_close(); return; }
            src_pos -= 1.0;
        }
        float t = (float)src_pos;
        for (int c = 0; c < 2; c++) {
            float v = (carry[0][c] * (1 - t) + carry[1][c] * t) * volume * 26000.0f;
            int s = out[i * 2 + c] + (int)v;
            out[i * 2 + c] = (int16_t)(s < -32768 ? -32768 : s > 32767 ? 32767 : s);
        }
        src_pos += step;
        if (fade_step > 0) { volume -= fade_step; if (volume <= 0) { music_close(); return; } }
    }
}
