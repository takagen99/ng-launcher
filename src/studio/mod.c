/* KOF Studio: mod files. A mod holds only the byte runs that differ from the user's set, so it carries the
 * user's edits and nothing else of the game. Format (little endian):
 *   "KOFMOD1\0", u32 set-name length, set name, u32 run count,
 *   per run: u8 region (REG_*), u32 offset, u32 length, data
 * The launcher applies a mod with --mod FILE right after loading the set (mod_apply_file). */
#include "studio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* standalone use (launcher): the regions are ng's; the studio's core.c provides the originals */
static uint8_t *region_ptr(int r, uint32_t *size)
{
    uint8_t *p = NULL; uint32_t n = 0;
    switch (r) {
    case REG_P: p = ng->prom;  n = ng->prom_size;  break;
    case REG_C: p = ng->crom;  n = ng->crom_size;  break;
    case REG_V: p = ng->vroma; n = ng->vroma_size; break;
    case REG_M: p = ng->m1;    n = ng->m1_size;    break;
    case REG_S: p = ng->fix;   n = ng->fix_size;   break;
    }
    *size = n;
    return p;
}

static void w32(FILE *f, uint32_t v) { uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; fwrite(b, 1, 4, f); }
static bool r32(FILE *f, uint32_t *v) { uint8_t b[4]; if (fread(b, 1, 4, f) != 4) return false; *v = b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24; return true; }

#ifndef STUDIO_MOD_APPLY_ONLY
/* runs closer than this are merged, which keeps the file small for scattered edits */
#define MERGE_GAP 16

size_t mod_changed_bytes(int r)
{
    uint32_t n; const uint8_t *p = region_ptr(r, &n), *o = studio_region_orig(r);
    if (!p || !o) return 0;
    size_t c = 0;
    for (uint32_t i = 0; i < n; i++) c += p[i] != o[i];
    return c;
}

void mod_revert(int r, uint32_t off, uint32_t len)
{
    uint32_t n; uint8_t *p = region_ptr(r, &n); const uint8_t *o = studio_region_orig(r);
    if (!p || !o || off >= n) return;
    if (len > n - off) len = n - off;
    memcpy(p + off, o + off, len);
}

bool mod_save(const char *path, char *err, size_t errn)
{
    FILE *f = fopen(path, "wb");
    if (!f) { snprintf(err, errn, "cannot write %s", path); return false; }
    fwrite("KOFMOD1", 1, 8, f);
    const char *set = studio_set_name();
    w32(f, (uint32_t)strlen(set)); fwrite(set, 1, strlen(set), f);
    long count_pos = ftell(f); w32(f, 0);
    uint32_t runs = 0; size_t bytes = 0;
    for (int r = 0; r < REG_COUNT; r++) {
        uint32_t n; const uint8_t *p = region_ptr(r, &n), *o = studio_region_orig(r);
        if (!p || !o) continue;
        for (uint32_t i = 0; i < n;) {
            if (p[i] == o[i]) { i++; continue; }
            uint32_t s = i, e = i + 1, gap = 0;
            for (uint32_t k = e; k < n && gap < MERGE_GAP; k++) {
                if (p[k] != o[k]) { e = k + 1; gap = 0; } else gap++;
            }
            fputc(r, f); w32(f, s); w32(f, e - s); fwrite(p + s, 1, e - s, f);
            runs++; bytes += e - s; i = e;
        }
    }
    fseek(f, count_pos, SEEK_SET); w32(f, runs);
    fclose(f);
    snprintf(err, errn, "%u changed runs, %zu bytes", runs, bytes);
    return true;
}
#endif

bool mod_apply_file(const char *path, char *err, size_t errn)
{
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, errn, "cannot open %s", path); return false; }
    char magic[8]; uint32_t sl, runs;
    if (fread(magic, 1, 8, f) != 8 || memcmp(magic, "KOFMOD1", 8) || !r32(f, &sl) || sl > 255) {
        fclose(f); snprintf(err, errn, "%s is not a KOF Studio mod", path); return false;
    }
    char set[256] = { 0 };
    if (fread(set, 1, sl, f) != sl || !r32(f, &runs)) { fclose(f); snprintf(err, errn, "truncated mod"); return false; }
    uint32_t applied = 0;
    for (uint32_t k = 0; k < runs; k++) {
        int r = fgetc(f); uint32_t off, len, n;
        if (r < 0 || !r32(f, &off) || !r32(f, &len)) break;
        uint8_t *p = region_ptr(r, &n);
        if (!p || off > n || len > n - off) { fclose(f); snprintf(err, errn, "mod run %u does not fit this set (made for %s)", k, set); return false; }
        if (fread(p + off, 1, len, f) != len) break;
        applied++;
    }
    fclose(f);
    if (applied != runs) { snprintf(err, errn, "truncated mod (%u of %u runs)", applied, runs); return false; }
    snprintf(err, errn, "mod for %s: %u runs applied", set, runs);
    return true;
}
