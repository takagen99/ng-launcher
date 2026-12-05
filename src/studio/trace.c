/* KOF Studio: scripted input and tracing, the tools used to locate game data tables.
 *
 * A trace runs the game frame by frame and records, for each frame in a range, the 68000 work RAM and every
 * P-ROM byte the CPU read as data (instruction fetches filtered out), as P-ROM offsets: the bank window at
 * $200000 is mapped through the current bank. Comparing frames where a character does a move with frames where
 * it stands shows which ROM tables belong to that move. */
#include "studio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- input scripts: "FRAME[-END] key+key" (kof98recomp's format) ------------------------------------ */
typedef struct { uint64_t from, to; uint8_t p1, p2, st; uint32_t poke_addr; uint8_t poke_val; bool poke; } Step;
static Step *steps;
static int nsteps;

bool studio_script_load(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        if (line[0] < '0' || line[0] > '9') continue;
        Step s = { 0 };
        char keys[200] = "";
        unsigned long long a, b;
        if (sscanf(line, "%llu-%llu %199s", &a, &b, keys) == 3) { s.from = a; s.to = b; }
        else if (sscanf(line, "%llu %199s", &a, keys) == 2) { s.from = a; s.to = a + 5; }
        else continue;
        if (!strcmp(keys, "poke")) {            /* "FROM-TO poke ADDR=BYTE": write a work RAM byte each frame */
            const char *q = strstr(line, "poke") + 4;
            unsigned ad, val;
            if (sscanf(q, " %x=%x", &ad, &val) != 2) continue;
            s.poke = true; s.poke_addr = ad & 0x1FFFFF; s.poke_val = (uint8_t)val;
            keys[0] = 0;
        }
        for (char *k = strtok(keys, "+"); k; k = strtok(NULL, "+")) {
            int two = !strncmp(k, "p2", 2);
            const char *n = two ? k + 2 : k;
            uint8_t bit = !strcmp(n, "a") ? IN_A : !strcmp(n, "b") ? IN_B : !strcmp(n, "c") ? IN_C : !strcmp(n, "d") ? IN_D :
                          !strcmp(n, "up") ? IN_UP : !strcmp(n, "down") ? IN_DOWN : !strcmp(n, "left") ? IN_LEFT :
                          !strcmp(n, "right") ? IN_RIGHT : 0;
            if (!strcmp(n, "start")) s.st |= two ? ST_P2START : ST_P1START;
            else if (!strcmp(k, "start2")) s.st |= ST_P2START;
            else if (two) s.p2 |= bit; else s.p1 |= bit;
        }
        steps = realloc(steps, sizeof *steps * (size_t)(nsteps + 1));
        steps[nsteps++] = s;
    }
    fclose(f);
    return true;
}

void studio_script_input(uint8_t *p1, uint8_t *p2, uint8_t *st)
{
    for (int i = 0; i < nsteps; i++)
        if (ng->frame >= steps[i].from && ng->frame <= steps[i].to) {
            *p1 |= steps[i].p1; *p2 |= steps[i].p2; *st |= steps[i].st;
            if (steps[i].poke) ng->ram[steps[i].poke_addr] = steps[i].poke_val;
        }
}

/* ---------- tracing ------------------------------------------------------------------------------------------ */
extern void (*ngl_read_hook)(uint32_t a, int size);
extern void (*ngl_pc_hook)(unsigned int pc);

static uint32_t cur_pc;
static FILE *reads_f;
static uint32_t *stamp;        /* per P-ROM byte: frame + 1 of the last record (one entry per byte and frame) */
static uint32_t cur_stamp;

static uint32_t prom_offset(uint32_t a)
{
    a &= 0xFFFFFF;
    if (a < 0x100000) return a < ng->prom_size ? a : 0xFFFFFFFF;
    if (a >= 0x200000 && a < 0x300000) {
        uint32_t o = ng->prom_bank_base + (a - 0x200000);
        return o < ng->prom_size ? o : 0xFFFFFFFF;
    }
    return 0xFFFFFFFF;
}

static void on_pc(unsigned int pc) { cur_pc = pc & 0xFFFFFF; }

static void on_read(uint32_t a, int size)
{
    a &= 0xFFFFFF;
    if (a >= cur_pc && a < cur_pc + 12) return;        /* the instruction and its operands */
    uint32_t o = prom_offset(a);
    if (o == 0xFFFFFFFF) return;
    for (int k = 0; k < size && o + k < ng->prom_size; k++) {
        if (stamp[o + k] == cur_stamp) continue;
        stamp[o + k] = cur_stamp;
        fprintf(reads_f, "%06x %06x\n", o + k, cur_pc);   /* offset, reading instruction */
    }
}

/* runs from power-on with the script; frames [from, to] are traced into prefix.ram (64 KiB per frame), prefix.vram and
   prefix.reads ("F frame" lines, then "offset pc" per byte read) */
bool studio_trace(const char *prefix, uint64_t from, uint64_t to)
{
    char p[1100];
    snprintf(p, sizeof p, "%s.ram", prefix);
    FILE *ram_f = fopen(p, "wb");
    snprintf(p, sizeof p, "%s.reads", prefix);
    reads_f = fopen(p, "w");
    snprintf(p, sizeof p, "%s.vram", prefix);
    FILE *vram_f = fopen(p, "wb");          /* VRAM words $0000-$87FF per frame (sprites, fix, SCB2-4) */
    if (!ram_f || !reads_f) { if (ram_f) fclose(ram_f); if (reads_f) fclose(reads_f); return false; }
    stamp = calloc(ng->prom_size, sizeof *stamp);
    studio_reset();
    while (ng->frame <= to) {
        bool on = ng->frame >= from;
        if (on) {
            cur_stamp = (uint32_t)ng->frame + 1;
            fprintf(reads_f, "F %llu\n", (unsigned long long)ng->frame);
            ngl_read_hook = on_read; ngl_pc_hook = on_pc;
        }
        uint8_t p1 = 0, p2 = 0, st = 0;
        studio_script_input(&p1, &p2, &st);
        studio_frame(p1, p2, st);
        ngl_read_hook = NULL; ngl_pc_hook = NULL;
        if (on) { fwrite(ng->ram + 0x100000, 1, 0x10000, ram_f); if (vram_f) fwrite(ng->vram, 2, 0x8800, vram_f); }
    }
    fclose(ram_f); fclose(reads_f); if (vram_f) fclose(vram_f);
    free(stamp); stamp = NULL;
    return true;
}

/* RAM write watch: every CPU write into [lo, hi) during frames [from, to], with the writing instruction */
extern void (*ngl_write_hook)(uint32_t a, int size, uint32_t v);
static uint32_t ww_lo, ww_hi;
static FILE *ww_out;
static unsigned long ww_count;

static void on_write(uint32_t a, int size, uint32_t v)
{
    if (a + (uint32_t)size <= ww_lo || a >= ww_hi) return;
    if (ww_count++ > 2000000) return;
    fprintf(ww_out, "%llu %3d %06x %d %0*x %06x\n", (unsigned long long)ng->frame, ng->vpos, a, size, size * 2, v, cur_pc);
}

bool studio_watch_writes(const char *path, uint32_t lo, uint32_t hi, uint64_t from, uint64_t to)
{
    ww_out = fopen(path, "w");
    if (!ww_out) return false;
    fprintf(ww_out, "# frame line address size value pc\n");
    ww_lo = lo; ww_hi = hi; ww_count = 0;
    studio_reset();
    while (ng->frame <= to) {
        bool on = ng->frame >= from;
        if (on) { ngl_write_hook = on_write; ngl_pc_hook = on_pc; }
        uint8_t p1 = 0, p2 = 0, st = 0;
        studio_script_input(&p1, &p2, &st);
        studio_frame(p1, p2, st);
        ngl_write_hook = NULL; ngl_pc_hook = NULL;
    }
    fclose(ww_out);
    return true;
}

void studio_script_clear(void) { free(steps); steps = NULL; nsteps = 0; }

void studio_script_poke(uint64_t from, uint64_t to, uint32_t addr, uint8_t val)
{
    Step s = { 0 };
    s.from = from; s.to = to; s.poke = true; s.poke_addr = addr & 0x1FFFFF; s.poke_val = val;
    steps = realloc(steps, sizeof *steps * (size_t)(nsteps + 1));
    steps[nsteps++] = s;
}
