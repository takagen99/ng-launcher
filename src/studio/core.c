/* KOF Studio: machine host. The same start-up and frame loop as the launcher (main.c), interpreter only. */
#include "studio.h"
#include "savestate.h"
#include "recomp_rt.h"
#include "platform.h"
#include "m68k.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* globals the launcher's main.c defines */
static NGCD machine;
NGCD *ng = &machine;
int ngl_int_carry;
double ngl_master_clock = MASTER_CLOCK_HOME;
bool ngl_mvs, ngl_free_play = true;
uint8_t ngl_in_coin;
uint8_t ngl_sram[0x10000];
bool ngl_sram_locked;
char ngl_game_name[128];
/* 0.16+: line timing and four-player globals of main.c. KOF Studio runs whole lines with the interpreter
   (studio_frame), so positions are the carry plus Musashi's position in the running slice, and a mid-line
   event break is not needed. */
int ngl_seg_break;
int ngl_cyc_line = M68K_CYC_PER_LINE;
bool ngl_ftc1b;
uint8_t ngl_in_p3, ngl_in_p4;
int ngl_musashi_boundary_pos(void);
int ngl_irq_wait_cycles(int pos)   /* as main.c: VPA autovector waits for the E clock on cartridge systems */
{
    if (ng->sys != SYS_AES) return 0;
    int64_t b = ((int64_t)ng->frame * LINES_PER_FRAME + ng->vpos) * ngl_cyc_line + pos;
    int w = (int)((5 - b) % 10);
    return w < 0 ? w + 10 : w;
}
int ngl_irq_boundary_pos(void) { return ngl_int_carry + ngl_musashi_boundary_pos(); }
int ngl_line_pos(void) { return ngl_pos_of(ngl_int_carry + ngl_musashi_insn_pos()); }
void ngl_seg_request_break(void) {}

static uint32_t framebuf[MAX_SCREEN_W * SCREEN_H];
static int s_width = SCREEN_W;
static char s_err[512], s_set[128], s_work[1024], s_boot[1100];
static uint8_t *orig[REG_COUNT];
static uint32_t orig_size[REG_COUNT];

void port_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}
void main_state(ngstate_t *s) { (void)s; }

const char *studio_error(void) { return s_err; }
const char *studio_set_name(void) { return s_set; }
const char *studio_work_dir(void) { return s_work; }
const uint32_t *studio_framebuffer(void) { return framebuf; }
int studio_screen_width(void) { return ngl_screen_w; }
void studio_set_width(int w) { s_width = w; }
uint32_t studio_game_id(void) { return cart_id(); }

static void mkdirs(const char *path)
{
    char d[1100];
    snprintf(d, sizeof d, "%s", path);
    for (char *p = d + 1; *p; p++)
        if ((*p == '/' || *p == '\\') && p[-1] != ':') { char c = *p; *p = 0; plat_mkdir(d); *p = c; }
    plat_mkdir(d);
}

uint8_t *studio_region(int r, uint32_t *size)
{
    uint8_t *p = NULL; uint32_t n = 0;
    switch (r) {
    case REG_P: p = ng->prom;  n = ng->prom_size;  break;
    case REG_C: p = ng->crom;  n = ng->crom_size;  break;
    case REG_V: p = ng->vroma; n = ng->vroma_size; break;
    case REG_M: p = ng->m1;    n = ng->m1_size;    break;
    case REG_S: p = ng->fix;   n = ng->fix_size;   break;
    }
    if (size) *size = n;
    return p;
}
const uint8_t *studio_region_orig(int r) { return r >= 0 && r < REG_COUNT ? orig[r] : NULL; }
const char *studio_region_name(int r)
{
    static const char *n[REG_COUNT] = { "P-ROM (program)", "C-ROM (sprites)", "V-ROM (samples)", "M1 (sound driver)", "S-ROM (fix layer)" };
    return r >= 0 && r < REG_COUNT ? n[r] : "?";
}

bool studio_open(const char *zip)
{
    s_err[0] = 0;
    ng->dip_count[0] = ng->dip_count[1] = -1;
    for (int i = 0; i < 10; i++) ng->dip_opt[i] = -1;
    ng->save_dir[0] = 0;          /* no memory card */
    ng->fixed_time = true;        /* reproducible runs */
    /* reopening (widescreen on/off): the previous set's regions go */
    free(ng->prom); if (ng->vromb != ng->vroma) free(ng->vromb); free(ng->crom); free(ng->vroma); free(ng->m1);
    ng->prom = ng->crom = ng->vroma = ng->vromb = ng->m1 = NULL;
    snd_invalidate();
    if (!cart_load(zip, -1)) {   /* (-1: board picked from the set, 0.16+) */ snprintf(s_err, sizeof s_err, "could not load the cartridge set %s", zip); return false; }
    extern int ngl_cart; ngl_cart = 1;
    {
        size_t dl = strlen(zip);
        const char *b = zip + dl;
        while (b > zip && b[-1] != '/' && b[-1] != '\\') b--;
        snprintf(s_set, sizeof s_set, "%.*s", (int)(zip + dl - 4 - b), b);
        snprintf(ngl_game_name, sizeof ngl_game_name, "%s", s_set);
    }
    /* widescreen before the originals are copied: mods never carry its patches */
    widescreen_setup(s_set, s_width);
    game_features_setup(s_set);
    music_setup(s_set);
    snprintf(s_work, sizeof s_work, "%s/user/studio/%s", plat_exe_dir(), s_set);
    mkdirs(s_work);
    for (int r = 0; r < REG_COUNT; r++) {
        uint32_t n; uint8_t *p = studio_region(r, &n);
        free(orig[r]); orig[r] = NULL; orig_size[r] = n;
        if (p && n) { orig[r] = malloc(n); memcpy(orig[r], p, n); }
    }
    hle_load_bios_data(NULL);
    video_init(NULL);
    bus_init();
    sound_init();
    m68k_init();
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);
    recomp_init();
    recomp_on_load("PROM", 0, ng->prom, ng->prom_size < 0x100000 ? ng->prom_size : 0x100000);
    hle_boot();
    state_init(framebuf, sizeof framebuf, cart_id());
    snprintf(s_boot, sizeof s_boot, "%s/boot.state", s_work);
    if (!state_save(s_boot)) { snprintf(s_err, sizeof s_err, "cannot write %s: %s", s_boot, state_error()); return false; }
    return true;
}

void studio_reset(void) { state_load(s_boot); }
bool studio_save_state(const char *path) { return state_save(path); }
bool studio_load_state(const char *path) { return state_load(path); }

void studio_frame(uint8_t p1, uint8_t p2, uint8_t status)
{
    ng->in_p1 = p1; ng->in_p2 = p2; ng->in_status = status; ngl_in_coin = 0;
    for (int line = 0; line < LINES_PER_FRAME; line++) {
        ng->vpos = line;
        video_line_begin();      /* the LSPC pipeline (0.16+): VRAM/palette write log of this line */
        if (line == VBLANK_LINE) {
            ng->irq_pending |= 1 << IRQ_VBLANK;
            if (ng->lspc_mode & 0x40) ng->timer_count = ng->timer_reload + 1;
            m68k_update_irq();
        }
        int run = M68K_CYC_PER_LINE - ngl_int_carry;
        int used = run > 0 ? m68k_execute(run) : 0;
        ngl_int_carry = used - run;
        if (ng->lspc_mode & 0x10) {
            ng->timer_count -= 384;
            if (ng->timer_count <= 0) {
                ng->irq_pending |= 1 << IRQ_TIMER;
                m68k_update_irq();
                if (ng->lspc_mode & 0x80) ng->timer_count += ng->timer_reload + 1;
                else ng->timer_count = INT64_MAX / 2;
            }
        }
        hle_watchdog_line();
        sound_run_line();
        video_line_end(line, framebuf);   /* output this line, render the next, parse the one after */
    }
    video_end_frame();
    hle_frame();
    sound_end_frame();
    ng->frame++;
}

void studio_sound_frame(void)
{
    for (int line = 0; line < LINES_PER_FRAME; line++) { ng->vpos = line; sound_run_line(); }
    sound_end_frame();
}

extern void (*ngl_ym_write_hook)(int part, uint8_t reg, uint8_t val);
void studio_set_ym_hook(studio_ym_hook_fn fn) { ngl_ym_write_hook = fn; }
