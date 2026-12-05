/* KOF Studio - asset browser and editor for Neo Geo cartridge sets, built on the Neo Geo Launcher core.
 *
 * The studio owns the one emulated machine (ng, ngcd.h) and runs it in the interpreter only: that keeps every
 * memory access observable (needed to locate game data tables) and makes ROM edits take effect immediately.
 *
 * Nothing extracted from a ROM is stored in the repository. Edits are saved as a mod file (mod.c): a list of
 * byte runs that differ from the user's own set, applied on top of it at load time. */
#ifndef STUDIO_H
#define STUDIO_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ngcd.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- core.c: machine host ------------------------------------------------------------------------ */
bool        studio_open(const char *zip_path);  /* load set, boot; false: studio_error() says why */
const char *studio_error(void);
const char *studio_set_name(void);              /* e.g. "kof98h" */
const char *studio_work_dir(void);              /* per-game folder for snapshots and exports */
void        studio_reset(void);                 /* back to power-on */
void        studio_frame(uint8_t p1, uint8_t p2, uint8_t status);   /* one video frame, inputs active high */
const uint32_t *studio_framebuffer(void);       /* studio_screen_width() x SCREEN_H, ARGB */
int         studio_screen_width(void);          /* 320, or wider when the set has a widescreen module */
void        studio_set_width(int w);            /* for the next studio_open */
bool        studio_save_state(const char *path);
bool        studio_load_state(const char *path);
uint32_t    studio_game_id(void);

/* untouched copies of the ROM regions as loaded (for mod diffs and "revert") */
enum { REG_P, REG_C, REG_V, REG_M, REG_S, REG_COUNT };
uint8_t    *studio_region(int r, uint32_t *size);       /* live (editable) data */
const uint8_t *studio_region_orig(int r);
const char *studio_region_name(int r);

/* sound-only mode: the 68000 is stopped, the Z80 driver and the YM2610 keep running */
void studio_sound_frame(void);

/* YM2610 register writes (sound.cpp hook): part 0 = port A ($04/$05), 1 = port B ($06/$07) */
typedef void (*studio_ym_hook_fn)(int part, uint8_t reg, uint8_t val);
void studio_set_ym_hook(studio_ym_hook_fn fn);

/* ---------- assets.c: decoders --------------------------------------------------------------------------- */
#define TILE_BYTES 128
uint32_t studio_tile_count(void);
void     tile_decode(uint32_t tile, uint8_t out[16 * 16]);          /* palette indices 0..15 */
void     tile_encode(uint32_t tile, const uint8_t in[16 * 16]);     /* writes into the live C-ROM */
uint32_t color_argb(uint16_t neo_color);
uint16_t color_from_rgb(uint8_t r, uint8_t g, uint8_t b);

/* ADPCM-A (YM2610 rhythm/voice channels): 4-bit, high nibble first, 12-bit accumulator, ~18.5 kHz */
#define ADPCMA_RATE 18518
size_t adpcma_decode(const uint8_t *src, size_t bytes, int16_t *out);  /* 2 samples per byte */
void   adpcma_encode(const int16_t *in, size_t samples, uint8_t *dst, size_t dst_bytes);  /* pads with silence */
/* ADPCM-B (delta-T): 4-bit, high nibble first */
size_t adpcmb_decode(const uint8_t *src, size_t bytes, int16_t *out);

bool   wav_write(const char *path, const int16_t *s, size_t frames, int channels, int rate);
/* reads 8/16-bit PCM WAV, mixed to mono and resampled to `rate`; returns malloc'd samples */
int16_t *wav_read_mono(const char *path, int rate, size_t *frames, char *err, size_t errn);
bool   png_write(const char *path, const uint32_t *argb, int w, int h);
bool   png_write_indexed(const char *path, const uint8_t *idx, int w, int h, const uint32_t *pal, int ncolors);
/* arttemplate.c: widescreen margin art templates of the backgrounds on screen; returns how many were written */
int    studio_art_templates(const char *dir, char *msg, size_t msgn);

/* ---------- soundlab.c: sound driver browser ------------------------------------------------------------- */
enum { SND_UNKNOWN = 0, SND_SILENT, SND_SFX, SND_MUSIC, SND_SYSTEM };
typedef struct {
    uint32_t start, end;    /* byte addresses in the V-ROM, end exclusive */
    uint8_t  type;          /* 0 ADPCM-A, 1 ADPCM-B */
    uint16_t deltan;        /* ADPCM-B playback rate */
} SampleRef;

typedef struct {
    int      code;
    int      kind;          /* SND_* */
    float    seconds;       /* audible length (capped at the scan length for music) */
    float    peak;          /* 0..1 */
    int      nsamples;
    int      samples[16];   /* indices into the sample table */
    char     label[48];     /* user label, saved with the scan */
} SoundInfo;

bool        snd_prepare(void);              /* boot to a quiet driver and keep a snapshot; slow once */
void        snd_play(int code);             /* restore the snapshot and send the command */
void        snd_stop(void);
int         snd_render(int16_t *out, int max_frames);   /* 44.1 kHz stereo, runs the driver as needed */
bool        snd_scan(float seconds, void (*progress)(int code, void *u), void *u);  /* all codes 0..255 */
bool        snd_scan_begin(void);           /* step-wise scan for the GUI: begin, code 0..255, end (saves) */
void        snd_scan_code(int code, float seconds);
bool        snd_scan_end(void);
bool        snd_prepared(void);
void        snd_invalidate(void);           /* the set was reloaded: make a new snapshot when needed */
SoundInfo  *snd_info(int code);
int         snd_sample_count(void);
SampleRef  *snd_sample(int i);
int16_t    *snd_sample_pcm(int i, size_t *frames, int *rate);   /* malloc'd mono */
bool        snd_sample_replace(int i, const char *wav_path, char *err, size_t errn);
bool        snd_save_index(void);
bool        snd_load_index(void);
bool        snd_export_wav(int code, float seconds, const char *path);

/* ---------- trace.c: scripted input, data tracing ------------------------------------------------------- */
bool studio_script_load(const char *path);     /* "FRAME[-END] key+key" lines (kof98recomp's format) */
void studio_script_input(uint8_t *p1, uint8_t *p2, uint8_t *st);   /* ORs in the keys for ng->frame */
bool studio_trace(const char *prefix, uint64_t from, uint64_t to);
void studio_script_clear(void);
/* writes into [lo, hi) during frames from..to (from power-on, with the script): "frame line addr size value pc" */
bool studio_watch_writes(const char *path, uint32_t lo, uint32_t hi, uint64_t from, uint64_t to);
void studio_script_poke(uint64_t from, uint64_t to, uint32_t addr, uint8_t val);
/* portraits.c: KOF98 win portraits of characters first..last, won from base_script (a Team VS win) */
int  studio_extract_portraits(const char *base_script, const char *dir, int first, int last);

/* ---------- mod.c: edits as patches over the user's set -------------------------------------------------- */
bool        mod_save(const char *path, char *err, size_t errn);    /* diff of the live regions vs. the originals */
bool        mod_apply_file(const char *path, char *err, size_t errn);  /* onto ng's regions (launcher too) */
size_t      mod_changed_bytes(int region);
void        mod_revert(int region, uint32_t off, uint32_t len);

#ifdef __cplusplus
}
#endif
#endif
