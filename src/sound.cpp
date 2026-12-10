/* Sound: the original Z80 sound driver (SOUND3.Z80 from the disc, or the M1 ROM) runs on a Z80 core
 * (floooh/chips) and drives a YM2610 (ymfm). CD-DA comes directly from the BIN image. Output: 44.1 kHz
 * stereo. */
#define CHIPS_IMPL
extern "C" {
#include "ngcd.h"
#include "savestate.h"
}
#include "z80.h"
#include "ymfm_opn.h"
#include <vector>
#include <cstring>
#include <cmath>

static const int OUT_RATE = 44100;

class YmIf : public ymfm::ymfm_interface {
public:
    int32_t timer[2] = { -1, -1 };   /* remaining YM cycles, -1 = off */
    bool irq = false;
    void ymfm_set_timer(uint32_t tnum, int32_t clocks) override { timer[tnum] = clocks; }
    void ymfm_update_irq(bool asserted) override { irq = asserted; }
    uint8_t ymfm_external_read(ymfm::access_class type, uint32_t address) override {
        if (ng->sys == SYS_AES) {     /* cartridge: V-ROMs (A and B possibly separate) */
            if (type == ymfm::ACCESS_ADPCM_A) return address < ng->vroma_size ? ng->vroma[address] : 0;
            if (type == ymfm::ACCESS_ADPCM_B) return address < ng->vromb_size ? ng->vromb[address] : 0;
            return 0;
        }
        if (type == ymfm::ACCESS_ADPCM_A || type == ymfm::ACCESS_ADPCM_B)
            return ng->pcm[address & 0xFFFFF];
        return 0;
    }
    void expire(uint32_t t) { m_engine->engine_timer_expired(t); }
};

static YmIf ymif;
static ymfm::ym2610 *ym;
static z80_t z80;
static uint64_t pins;
static bool nmi_pending;   /* a sound command is latched and not yet read (port $00) */
static bool nmi_enabled;   /* NEO-ZMC/Z80 NMI gate: OUT $08 enables, OUT $18 disables, off after reset (MAME
                              audio_cpu_enable_nmi_w, neogeodev wiki Z80 port map); a command that arrives while it
                              is off stays pending and raises the NMI once the driver enables it */
unsigned long snd_stat_cmd, snd_stat_ymw, snd_stat_nmi_ack;

static uint32_t ym_rate;
static int ym_div = 144;            /* YM cycles per sample */
static double ym_acc;                 /* YM clocks since the last sample (whole numbers) */
static std::vector<int32_t> ym_buf;   /* stereo pairs (L,R) of this frame */
static std::vector<int16_t> out_ring; /* finished 44.1 kHz samples */
static size_t ring_r, ring_w;
static int16_t cd_buf[588 * 2 * 8];
static int cd_avail, cd_idx;
static double out_acc;                /* fraction of 44.1 kHz output samples */

extern "C" int sound_output_rate(void) { return OUT_RATE; }

extern "C" void sound_init(void)
{
    ym = new ymfm::ym2610(ymif);
    /* STUDIO: KOF98 Anniversary Edition banks its new samples past 16 MB (ymfm_adpcm.cpp); only sets that big */
    ymfm::ymfm_kof98ae_bank = ng->sys == SYS_AES && ng->vroma_size > 0x1000000;
    ym->reset();
    ym_rate = ym->sample_rate((uint32_t)YM_CLOCK);
    /* cycles per sample as an integer (YM2610: 144): samples per line are thus exact and independent of the
       master clock, as on the hardware (512 YM cycles per raster line). */
    ym_div = (int)(YM_CLOCK / ym_rate + 0.5);
    out_ring.assign(OUT_RATE, 0);
    pins = z80_init(&z80);
}

extern "C" void sound_reset_z80(void)
{
    ng->z80_bank[0] = 0x1E; ng->z80_bank[1] = 0x0E; ng->z80_bank[2] = 0x06; ng->z80_bank[3] = 0x02;   /* linear initial mapping */
    pins = z80_reset(&z80);
    nmi_pending = false;
    nmi_enabled = false;
    ng->sound_reply = 0;
}

/* 68000 writes of the current line, delivered at their Z80 cycle (68000 cycle / 3) while the Z80 runs the line
   afterwards: two commands written a few hundred cycles apart keep that distance (Windjammers sends a prefix
   and the effect 858 68000 cycles later and its NMI handler must have finished the first one). */
static struct { int at; uint8_t cmd; } cmdq[16];
static int ncmdq;

extern "C" void sound_write_cmd_at(uint8_t cmd, int pos68k)
{
    if (ng->trace) port_log("snd cmd %02x (frame %llu line %d cycle %d)\n", cmd, (unsigned long long)ng->frame, ng->vpos, pos68k);
    snd_stat_cmd++;
    if (ncmdq == 16) { ng->sound_cmd = cmdq[0].cmd; nmi_pending = true; memmove(cmdq, cmdq + 1, sizeof cmdq[0] * 15); ncmdq--; }
    int at = pos68k / 3;
    cmdq[ncmdq].at = at < 0 ? 0 : at > Z80_CYC_PER_LINE - 1 ? Z80_CYC_PER_LINE - 1 : at;
    cmdq[ncmdq].cmd = cmd;
    ncmdq++;
}

/* BIOS HLE (no cycle position): at once */
extern "C" void sound_write_cmd(uint8_t cmd)
{
    cmd = music_command(cmd);   /* STUDIO: MP3 music replacement (music.c) */
    ng->sound_cmd = cmd;
    snd_stat_cmd++;
    if (ng->trace) port_log("snd cmd %02x (frame %llu line %d)\n", cmd, (unsigned long long)ng->frame, ng->vpos);
    nmi_pending = true;
}

/* Cartridge Z80: $0000-$7FFF M1 fixed, $8000-$BFFF/$C000-$DFFF/$E000-$EFFF/$F000-$F7FF banks (16/8/4/2 KiB),
   $F800-$FFFF RAM 2 KiB. Bank select: IN from port $08-$0B, upper address byte = bank. */
static inline uint8_t *cart_z80_ptr(uint16_t a, bool wr)
{
    if (a >= 0xF800) return &ng->z80ram[a];
    if (wr) return NULL;
    uint32_t o;
    if (a < 0x8000) o = a;
    else if (a < 0xC000) o = (uint32_t)ng->z80_bank[3] * 0x4000 + (a & 0x3FFF);
    else if (a < 0xE000) o = (uint32_t)ng->z80_bank[2] * 0x2000 + (a & 0x1FFF);
    else if (a < 0xF000) o = (uint32_t)ng->z80_bank[1] * 0x1000 + (a & 0x0FFF);
    else o = (uint32_t)ng->z80_bank[0] * 0x0800 + (a & 0x07FF);
    return ng->m1_size ? &ng->m1[o % ng->m1_size] : NULL;
}

static uint8_t io_read(uint8_t port, uint16_t addr)
{
    if (ng->sys == SYS_AES && port >= 0x08 && port <= 0x0B) {
        ng->z80_bank[port - 0x08] = (uint8_t)(addr >> 8);
        return 0;
    }
    switch (port) {
    case 0x00: nmi_pending = false; snd_stat_nmi_ack++; return ng->sound_cmd;
    case 0x04: return ym->read(0);
    case 0x05: return ym->read(1);
    case 0x06: return ym->read(2);
    case 0x07: return ym->read(3);
    }
    return 0;
}

/* STUDIO: observer for YM2610 register writes (part 0 = port A, 1 = port B); NULL in the launcher */
extern "C" { void (*ngl_ym_write_hook)(int part, uint8_t reg, uint8_t val) = nullptr; }
static uint8_t ym_latch[2];

static void io_write(uint8_t port, uint8_t v)
{
    switch (port) {
    case 0x04: case 0x05: case 0x06: case 0x07:
        if (!(port & 1)) ym_latch[(port >> 1) & 1] = v;
        else if (ngl_ym_write_hook) ngl_ym_write_hook((port >> 1) & 1, ym_latch[(port >> 1) & 1], v);
        if (!(port & 1)) {} else {          /* investigation: NGL_YM_RAW=file logs port B (ADPCM-A) writes */
            static FILE *raw; static int tried;
            if (!tried) { tried = 1; if (getenv("NGL_YM_RAW")) raw = fopen(getenv("NGL_YM_RAW"), "w"); }
            if (raw && (port >> 1) & 1) fprintf(raw, "%llu %02X %02X%c", (unsigned long long)ng->frame, ym_latch[1], v, 10);
        }
        ym->write(port & 3, v); snd_stat_ymw++; break;
    case 0x0C: ng->sound_reply = v; break;
    case 0x00: ng->sound_cmd = 0; break;   /* clears the command latch */
    }
    if ((port & 0x1C) == 0x08) nmi_enabled = true;
    else if ((port & 0x1C) == 0x18) nmi_enabled = false;
}

/* YM2610 timers A/B: they count without a pause, a reload starts from the overflow. Stepped with the Z80 (every
   Z80 cycle = 2 YM clocks), so the timer interrupt reaches the Z80 at the right cycle and the period is not
   rounded up to the stepping (stepping once per line made every period a multiple of 512 YM clocks: music too
   slow). */
static inline void ym_timers(int clocks)
{
    for (int t = 0; t < 2; t++) {
        if (ymif.timer[t] < 0) continue;
        ymif.timer[t] -= clocks;
        if (ymif.timer[t] <= 0) {
            int32_t over = ymif.timer[t];
            ymif.timer[t] = -1;
            ymif.expire((uint32_t)t);   /* the engine may reload the timer */
            if (ymif.timer[t] > 0) ymif.timer[t] += over;
        }
    }
}

/* two YM clocks (one Z80 cycle): timers, and a sample whenever one is complete, so register writes and the
   timer B prescaler phase (ymfm counts it in samples) come at the right clock */
static inline void ym_clock2(void)
{
    ym_timers(2);
    ym_acc += 2;
    if (ym_acc >= ym_div) {
        ym_acc -= ym_div;
        ymfm::ym2610::output_data o;
        ym->generate(&o, 1);
        ym_buf.push_back(o.data[0] + o.data[2] / 2);
        ym_buf.push_back(o.data[1] + o.data[2] / 2);
    }
}

extern "C" void sound_run_line(void)
{
    if (!ng->z80_reset) {
        int qi = 0;
        for (int c = 0; c < Z80_CYC_PER_LINE; c++) {
            while (qi < ncmdq && cmdq[qi].at <= c) { ng->sound_cmd = cmdq[qi].cmd; nmi_pending = true; qi++; }
            if (nmi_pending && nmi_enabled) pins |= Z80_NMI; else pins &= ~Z80_NMI;
            if (ymif.irq) pins |= Z80_INT; else pins &= ~Z80_INT;
            pins = z80_tick(&z80, pins);
            ym_clock2();                             /* YM clock = 2 x Z80 clock */
            if (pins & Z80_MREQ) {
                uint16_t a = Z80_GET_ADDR(pins);
                if (ng->sys == SYS_AES) {
                    if (pins & Z80_RD) { uint8_t *p = cart_z80_ptr(a, false); Z80_SET_DATA(pins, p ? *p : 0xFF); }
                    else if (pins & Z80_WR) { uint8_t *p = cart_z80_ptr(a, true); if (p) *p = Z80_GET_DATA(pins); }
                }
                else if (pins & Z80_RD) { Z80_SET_DATA(pins, ng->z80ram[a]); }
                else if (pins & Z80_WR) { ng->z80ram[a] = Z80_GET_DATA(pins); }
            } else if (pins & Z80_IORQ) {
                uint8_t port = (uint8_t)Z80_GET_ADDR(pins);
                if (pins & Z80_M1) { Z80_SET_DATA(pins, 0xFF); }
                else if (pins & Z80_RD) { Z80_SET_DATA(pins, io_read(port, Z80_GET_ADDR(pins))); }
                else if (pins & Z80_WR) { io_write(port, Z80_GET_DATA(pins)); }
            }
        }
        for (; qi < ncmdq; qi++) { ng->sound_cmd = cmdq[qi].cmd; nmi_pending = true; }
        /* NMI is edge-triggered: release the pin after acceptance */
        if (!(nmi_pending && nmi_enabled)) pins &= ~Z80_NMI;
    }
    else for (int qi = 0; qi < ncmdq; qi++) { ng->sound_cmd = cmdq[qi].cmd; nmi_pending = true; }
    ncmdq = 0;
    if (ng->z80_reset) for (int c = 0; c < Z80_CYC_PER_LINE; c++) ym_clock2();   /* the YM runs on while the Z80
                                                                                    is held in reset */
}

static void cdda_next(int32_t *l, int32_t *r)
{
    *l = *r = 0;
    if (!ng->cdda_track || ng->cdda_paused) return;
    if (cd_idx >= cd_avail) {
        if (ng->cdda_pos >= ng->cdda_len) {
            if (ng->cdda_loop) ng->cdda_pos = 0;
            else { ng->cdda_track = 0; return; }
        }
        uint32_t n = ng->cdda_len - ng->cdda_pos;
        if (n > 8) n = 8;
        size_t got = disc_read_audio(ng->cdda_start + ng->cdda_pos, n, cd_buf);
        if (!got) { ng->cdda_track = 0; return; }
        ng->cdda_pos += (uint32_t)got;
        cd_avail = (int)got * 588;
        cd_idx = 0;
    }
    *l = cd_buf[cd_idx * 2];
    *r = cd_buf[cd_idx * 2 + 1];
    cd_idx++;
}

static inline int16_t clamp16(int32_t v) { return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }

/* At the end of the frame: resample the YM buffer to 44.1 kHz and mix with CD-DA. */
extern "C" void sound_end_frame(void)
{
    out_acc += (double)OUT_RATE * LINES_PER_FRAME * Z80_CYC_PER_LINE / Z80_CLOCK;
    int n = (int)out_acc;
    out_acc -= n;
    size_t in_n = ym_buf.size() / 2;
    for (int i = 0; i < n; i++) {
        int32_t yl = 0, yr = 0;
        if (in_n) {
            double pos = (double)i * in_n / n;
            size_t k = (size_t)pos;
            if (k >= in_n) k = in_n - 1;
            yl = ym_buf[k * 2]; yr = ym_buf[k * 2 + 1];
        }
        int32_t cl, cr;
        cdda_next(&cl, &cr);
        {   /* investigation: NGL_PCM_OUT=file.raw writes the mixed output (16-bit stereo 44.1 kHz) */
            static FILE *pf; static int tried;
            if (!tried) { tried = 1; if (getenv("NGL_PCM_OUT")) pf = fopen(getenv("NGL_PCM_OUT"), "wb"); }
            if (pf) { int16_t o2[2] = { clamp16(yl + (cl * 3) / 4), clamp16(yr + (cr * 3) / 4) }; fwrite(o2, 2, 2, pf); if (ng->frame % 60 == 0) fflush(pf); }
        }
        size_t next = (ring_w + 2) % out_ring.size();
        if (next == ring_r) continue; /* buffer full: dropped */
        out_ring[ring_w] = clamp16(yl + (cl * 3) / 4);
        out_ring[ring_w + 1] = clamp16(yr + (cr * 3) / 4);

        ring_w = next;
    }
    ym_buf.clear();
}

extern "C" int sound_fetch(int16_t *out, int max_frames)
{
    int n = 0;
    while (n < max_frames && ring_r != ring_w) {
        out[n * 2] = out_ring[ring_r];
        out[n * 2 + 1] = out_ring[ring_r + 1];
        ring_r = (ring_r + 2) % out_ring.size();
        n++;
    }
    music_mix(out, n);          /* STUDIO: a replacement track, if one plays */
    return n;
}

extern "C" void sound_stats(void)
{
    port_log("Sound: %lu commands, %lu NMI acknowledges, %lu YM writes, Z80 PC=%04x\n",
             snd_stat_cmd, snd_stat_nmi_ack, snd_stat_ymw, z80.pc);
}

/* optional tail (0.16): the NMI gate; older states had none and behaved as if it were always enabled */
extern "C" void sound_state_tail(ngstate_t *s)
{
    if (!st_more(s)) { nmi_enabled = true; return; }
    ST_IO(s, nmi_enabled);
}

/* save states: Z80, YM2610 (ymfm's own serialisation), timers, partial samples and the CD-DA buffer. Queued
   output samples are not state: they are dropped on load. */
extern "C" void sound_state(ngstate_t *s)
{
    uint32_t zsize = (uint32_t)sizeof z80;
    ST_IO(s, zsize);
    if (zsize != sizeof z80) { st_fail(s); return; }
    ST_IO(s, z80);
    ST_IO(s, pins);
    ST_IO(s, nmi_pending);
    ST_IO(s, ymif.timer);
    ST_IO(s, ymif.irq);
    ST_IO(s, ym_acc);
    ST_IO(s, out_acc);
    ST_IO(s, cd_buf);
    ST_IO(s, cd_avail);
    ST_IO(s, cd_idx);
    std::vector<uint8_t> ybuf;
    uint32_t ylen = 0;
    if (st_saving(s)) {
        ymfm::ymfm_saved_state ys(ybuf, true);
        ym->save_restore(ys);
        ylen = (uint32_t)ybuf.size();
    }
    ST_IO(s, ylen);
    if (ylen > (1u << 20)) { st_fail(s); return; }
    ybuf.resize(ylen);
    st_io(s, ybuf.data(), ylen);
    if (!st_saving(s)) {
        ymfm::ymfm_saved_state ys(ybuf, false);
        ym->save_restore(ys);
        ym_buf.clear();
        ring_r = ring_w;
    }
}
