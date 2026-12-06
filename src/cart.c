/* Load cartridge sets (MAME/FBNeo ZIP) - Neo Geo AES/MVS games in home mode. The ROM files are read at
 * runtime from the user's set; the repository contains no game data.
 * Assignment by file extension (MAME naming "<NGH>-<type><n>.<type><n>"):
 *   p1..p5, sp2, ep1..ep4   P-ROM (68k program), concatenated in numeric order
 *   s1                      S-ROM (FIX layer, 128 KiB)
 *   m1                      M1-ROM (Z80 program)
 *   v1..v4                  V-ROM, ADPCM-A and -B share the area
 *   v11..v14 / v21..v24     separate V-ROMs for ADPCM-A and -B
 *   c1..c8                  C-ROM pairs (c1/c2 = bit planes 0-1 / 2-3), byte-interleaved
 * BIOS files in the same ZIP (sp1, sfix, sm1, lo, rom, bin, 1024) are skipped. P-ROMs are stored word-wise
 * byte-swapped in MAME sets, with a 2 MiB P1 often also with swapped halves (ROM_CONTINUE). Instead of a
 * table per game the loader checks the header: "NEO-GEO" at $100 of the first MB (68k view) must match,
 * otherwise the halves are swapped. */
#include "ngcd.h"
#include "miniz.h"
#include "recomp_rt.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <strings.h>

typedef struct { char name[64]; int kind, num; uint8_t *data; size_t size; uint32_t crc; } Part;
enum { K_NONE, K_P, K_S, K_M, K_V, K_VA, K_VB, K_C, K_SMA };

static int classify(const char *name, int *num)
{
    const char *dot = strrchr(name, '.');
    if (!dot) return K_NONE;
    if (dot - name >= 3 && dot[-3] == '-' && strcasecmp(dot, ".bin") == 0) {   /* Homebrew: "dig-s1.bin", "...-m1.bin" */
        char t = (char)tolower((unsigned char)dot[-2]);
        if (dot[-1] == '1' && t == 's') { *num = 1; return K_S; }
        if (dot[-1] == '1' && t == 'm') { *num = 1; return K_M; }
    }
    /* STUDIO: ".bin" sets with a letter between the kind and the number, e.g. kof98h "242-mg1.bin" */
    if (dot - name >= 4 && dot[-4] == '-' && dot[-1] == '1' && strcasecmp(dot, ".bin") == 0 &&
        tolower((unsigned char)dot[-3]) == 'm') { *num = 1; return K_M; }
    /* STUDIO: hack sets with a suffix after the number, e.g. kof98ae "242-p1ae.bin", "242-c5ae.bin"; its C-ROMs
     * past c9 are "c91ae".."c93ae" (c10-c12) */
    const char *dash = strrchr(name, '-');
    if (dash && strcasecmp(dot, ".bin") == 0 && dot - dash >= 3 && isdigit((unsigned char)dash[2])) {
        char t = (char)tolower((unsigned char)dash[1]);
        const char *q = dash + 2; int d = 0, nd = 0;
        while (isdigit((unsigned char)*q)) { d = d * 10 + (*q - '0'); q++; nd++; }
        bool suffix = q < dot && isalpha((unsigned char)*q);
        if (suffix || (nd == 1 && q == dot && t != 's' && t != 'm')) {
            if (nd == 2 && d >= 91) d = 9 + (d - 90);
            *num = d;
            switch (t) {
            case 'p': return K_P;
            case 's': if (d == 1) return K_S; break;
            case 'm': if (d == 1) return K_M; break;
            case 'v': return K_V;
            case 'c': return K_C;
            }
        }
    }
    char ext[16]; int n = 0;
    for (const char *p = dot + 1; *p && n < 15; p++) ext[n++] = (char)tolower((unsigned char)*p);
    ext[n] = 0;
    *num = 0;
    if (!strcmp(ext, "neo-sma")) return K_SMA;
    if (!strcmp(ext, "sp2")) { *num = 2; return K_P; }
    if (ext[0] == 'e' && ext[1] == 'p' && isdigit((unsigned char)ext[2]) && !ext[3]) { *num = ext[2] - '0'; return K_P; }   /* EPROM variant (samsho3) */
    if (ext[0] && isdigit((unsigned char)ext[1]) && !ext[2]) {
        *num = ext[1] - '0';
        switch (ext[0]) {
        case 'p': return K_P;
        case 's': return *num == 1 ? K_S : K_NONE;
        case 'm': return *num == 1 ? K_M : K_NONE;
        case 'v': return K_V;
        case 'c': return K_C;
        }
    }
    if (ext[0] == 'v' && isdigit((unsigned char)ext[1]) && isdigit((unsigned char)ext[2]) && !ext[3]) {
        *num = ext[2] - '0';
        return ext[1] == '1' ? K_VA : ext[1] == '2' ? K_VB : K_NONE;
    }
    return K_NONE;
}

static int cmp_part(const void *a, const void *b)
{
    const Part *x = a, *y = b;
    return x->kind != y->kind ? x->kind - y->kind : x->num - y->num;
}

/* load table from MAME (tools/mame_layouts.py): region 0 P, 1 C, 2 V-A, 3 V-B */
typedef struct { const char *file; uint8_t region; uint32_t src, dst, len, crc; } CartLoad;
typedef struct { const char *name; uint32_t size[4]; int first, count; } CartLayout;
#include "cart_layouts.inc"

static const CartLayout *find_layout(const char *set)
{
    for (size_t i = 0; i < sizeof cart_layouts / sizeof *cart_layouts; i++)
        if (!strcasecmp(cart_layouts[i].name, set)) return &cart_layouts[i];
    return NULL;
}

static Part *find_part(Part *pt, int np, const char *file)
{
    for (int i = 0; i < np; i++) if (!strcasecmp(pt[i].name, file)) return &pt[i];
    return NULL;
}
static Part *find_load(Part *pt, int np, const CartLoad *e)   /* name, otherwise CRC32 (different naming) */
{
    Part *p = find_part(pt, np, e->file);
    for (int i = 0; !p && e->crc && i < np; i++) if (pt[i].crc == e->crc) p = &pt[i];
    return p;
}

/* Fills P/C/V from the table; false (nothing assigned) if a file is missing or too short */
static bool apply_layout(const CartLayout *L, Part *pt, int np)
{
    for (int i = 0; i < L->count; i++) {
        const CartLoad *e = &cart_loads[L->first + i];
        Part *p = find_load(pt, np, e);
        if (!p || e->src + e->len > p->size) { port_log("cart: %s missing or too short - assigning by extension\n", e->file); return false; }
        uint32_t span = e->region == 1 ? (e->dst & ~1u) + 2 * e->len : e->region == 4 ? (e->dst & ~3u) + 2 * e->len : e->dst + e->len;
        if (span > L->size[e->region == 4 ? 0 : e->region]) { port_log("cart: load entry %s outside the region\n", e->file); return false; }
    }
    ng->prom = calloc(1, L->size[0]); ng->prom_size = L->size[0];
    ng->crom = calloc(1, L->size[1]); ng->crom_size = L->size[1];
    ng->vroma = calloc(1, L->size[2] ? L->size[2] : 1); ng->vroma_size = L->size[2];
    if (L->size[3]) { ng->vromb = calloc(1, L->size[3]); ng->vromb_size = L->size[3]; }
    else { ng->vromb = ng->vroma; ng->vromb_size = ng->vroma_size; }
    for (int i = 0; i < L->count; i++) {
        const CartLoad *e = &cart_loads[L->first + i];
        const uint8_t *d = find_load(pt, np, e)->data + e->src;
        switch (e->region) {
        case 0: for (uint32_t k = 0; k < e->len; k++) ng->prom[e->dst + (k ^ 1)] = d[k]; break;   /* word-swapped */
        case 4: for (uint32_t k = 0; k < e->len; k++) ng->prom[e->dst + ((k >> 1) << 2) + ((k & 1) ^ 1)] = d[k]; break;
        case 1: for (uint32_t k = 0; k < e->len; k++) ng->crom[(e->dst & ~1u) + 2 * k + (e->dst & 1)] = d[k]; break;
        case 2: memcpy(ng->vroma + e->dst, d, e->len); break;
        case 3: memcpy(ng->vromb + e->dst, d, e->len); break;
        }
    }
    return true;
}

static bool header_ok(const uint8_t *p, size_t n)
{
    return n >= 0x108 && !memcmp(p + 0x100, "NEO-GEO", 7);
}

static uint8_t *concat(Part *pt, int np, int kind, uint32_t *size)
{
    size_t tot = 0;
    for (int i = 0; i < np; i++) if (pt[i].kind == kind) tot += pt[i].size;
    if (!tot) { *size = 0; return NULL; }
    uint8_t *d = malloc(tot), *w = d;
    for (int i = 0; i < np; i++) if (pt[i].kind == kind) { memcpy(w, pt[i].data, pt[i].size); w += pt[i].size; }
    *size = (uint32_t)tot;
    return d;
}

typedef struct { const char *name, *parent, *year, *maker, *title; } CartTitle;
#include "cart_titles.inc"

/* Library view: metadata of a set (MAME GAME() line); NULL if unknown. */
const char *cart_title(const char *set, const char **year, const char **maker)
{
    for (size_t i = 0; i < sizeof cart_titles / sizeof cart_titles[0]; i++)
        if (!strcasecmp(cart_titles[i].name, set)) {
            if (year) *year = cart_titles[i].year;
            if (maker) *maker = cart_titles[i].maker;
            return cart_titles[i].title;
        }
    return NULL;
}

/* Library view: cheap check whether a ZIP is a Neo Geo cartridge set (central directory only, nothing is
 * unpacked): known MAME layout, or at least one P-ROM and one C-ROM file. BIOS archives are rejected. */
/* STUDIO: file name of a path with '/' or '\' separators (Windows paths from the command line) */
static const char *path_base(const char *p)
{
    const char *b = p;
    for (const char *q = p; *q; q++) if (*q == '/' || *q == '\\') b = q + 1;
    return b;
}

bool cart_probe(const char *zip_path)
{
    const char *base = path_base(zip_path);
    char set[64]; snprintf(set, sizeof set, "%s", base);
    char *dot = strrchr(set, '.'); if (dot) *dot = 0;
    if (!strcasecmp(set, "neogeo") || !strcasecmp(set, "neocdz") || !strcasecmp(set, "aes")) return false;
    if (find_layout(set)) return true;
    mz_zip_archive z;
    memset(&z, 0, sizeof z);
    if (!mz_zip_reader_init_file(&z, zip_path, 0)) return false;
    bool have_p = false, have_c = false;
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&z); i++) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&z, i, &st) || st.m_is_directory) continue;
        int num, k = classify(st.m_filename, &num);
        if (k == K_P && num >= 1) have_p = true;
        if (k == K_C) have_c = true;
    }
    mz_zip_reader_end(&z);
    return have_p && have_c;
}

bool cart_have_lo;   /* 000-lo.lo loaded from the set (video_init then keeps ng->zoomy) */

bool cart_load(const char *zip_path)
{
    mz_zip_archive z;
    memset(&z, 0, sizeof z);
    if (!mz_zip_reader_init_file(&z, zip_path, 0)) { port_log("cart: %s is not a readable ZIP\n", zip_path); return false; }
    Part pt[128]; int np = 0;
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&z) && np < 128; i++) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&z, i, &st) || st.m_is_directory) continue;
        int num, k = classify(st.m_filename, &num);
        if (st.m_uncomp_size > 0x200000 * 8 + 1 && k == K_NONE) continue;
        Part *p = &pt[np];
        snprintf(p->name, sizeof p->name, "%s", st.m_filename);
        p->kind = k; p->num = num; p->crc = st.m_crc32;
        p->data = mz_zip_reader_extract_to_heap(&z, i, &p->size, 0);
        if (!p->data) { port_log("cart: cannot unpack %s\n", st.m_filename); continue; }
        np++;
    }
    mz_zip_reader_end(&z);
    qsort(pt, (size_t)np, sizeof *pt, cmp_part);

    char set[64]; {
        const char *b = path_base(zip_path);
        snprintf(set, sizeof set, "%s", b);
        char *dot = strrchr(set, '.'); if (dot) *dot = 0;
    }
    bool ok = true, have_s = false, sma = false, known = cart_prot_known(set);
    for (int i = 0; i < np; i++) { have_s |= pt[i].kind == K_S; sma |= pt[i].kind == K_SMA; }
    if (known) have_s = true, sma = false;
    if (sma) { port_log("cart: SMA-protected set - not supported\n"); ok = false; }
    if (ok && !have_s) { port_log("cart: no S-ROM - probably an encrypted set (CMC), not supported\n"); ok = false; }

    const CartLayout *lay = ok ? find_layout(set) : NULL;
    bool by_table = lay && apply_layout(lay, pt, np);
    if (ok && !by_table) {
        /* P-ROM: swap parts word-wise, swap the halves of a 2 MiB part if needed (header check) */
        for (int i = 0; i < np; i++) if (pt[i].kind == K_P) {
            uint8_t *d = pt[i].data; size_t n = pt[i].size;
            for (size_t k = 0; k + 1 < n; k += 2) { uint8_t t = d[k]; d[k] = d[k + 1]; d[k + 1] = t; }
        }
        ng->prom = concat(pt, np, K_P, &ng->prom_size);
        if (!ng->prom) { port_log("cart: no P-ROM\n"); ok = false; }
        else if (!header_ok(ng->prom, ng->prom_size)) {
            if (ng->prom_size >= 0x200000 && header_ok(ng->prom + 0x100000, ng->prom_size - 0x100000)) {
                uint8_t *t = malloc(0x100000);              /* first two MiB: swap halves */
                memcpy(t, ng->prom, 0x100000);
                memmove(ng->prom, ng->prom + 0x100000, 0x100000);
                memcpy(ng->prom + 0x100000, t, 0x100000);
                free(t);
                port_log("cart: P-ROM halves swapped (header check)\n");
            } else { port_log("cart: P-ROM without NEO-GEO header\n"); ok = false; }
        }
    }
    if (ok) {
        uint32_t s_size, m_size;
        uint8_t *s = concat(pt, np, K_S, &s_size);
        if (s && !known) {
            memset(ng->fix, 0, sizeof ng->fix);
            memcpy(ng->fix, s, s_size < sizeof ng->fix ? s_size : sizeof ng->fix);
            ng->fix_size = s_size < sizeof ng->fix ? s_size : sizeof ng->fix;
            if (s_size > sizeof ng->fix) port_log("cart: S-ROM %u KiB, only 512 KiB used\n", s_size >> 10);
        }
        free(s);
        ng->m1 = concat(pt, np, K_M, &m_size); ng->m1_size = m_size;
        if (!by_table) {
        ng->vroma = concat(pt, np, K_VA, &ng->vroma_size);
        ng->vromb = concat(pt, np, K_VB, &ng->vromb_size);
        if (!ng->vroma) {
            ng->vroma = concat(pt, np, K_V, &ng->vroma_size);
            ng->vromb = ng->vroma; ng->vromb_size = ng->vroma_size;
        }
        /* C-ROM: byte-interleave the pairs (c1,c2), (c3,c4) ... */
        size_t ctot = 0;
        for (int i = 0; i < np; i++) if (pt[i].kind == K_C) ctot += pt[i].size;
        ng->crom = calloc(1, ctot ? ctot : 1); ng->crom_size = (uint32_t)ctot;
        size_t at = 0;
        for (int i = 0; i + 1 < np; i++) {
            if (pt[i].kind != K_C || (pt[i].num & 1) == 0) continue;
            Part *a = &pt[i], *b = &pt[i + 1];
            if (b->kind != K_C || b->num != a->num + 1 || b->size != a->size) {
                port_log("cart: C-ROM pair for %s incomplete\n", a->name); ok = false; break;
            }
            for (size_t k = 0; k < a->size; k++) { ng->crom[at + 2 * k] = a->data[k]; ng->crom[at + 2 * k + 1] = b->data[k]; }
            at += a->size * 2;
        }
        }
        if (!ng->m1) { port_log("cart: no M1-ROM\n"); ok = false; }
    }
    if (ok && by_table) {                                 /* decryption/protection (cart_prot.c), then the
                                                             header */
        if (!ng->fix_size) ng->fix_size = 0x20000;
        cart_prot_load(set);
        if (!header_ok(ng->prom, ng->prom_size)) {
            port_log("cart: P-ROM without NEO-GEO header (table):");
            for (int k = 0; k < 16; k++) port_log(" %02x", ng->prom[0x100 + k]);
            port_log("\n");
            ok = false;
        }
    }
    Part *lo = find_part(pt, np, "000-lo.lo");          /* exact zoom table from the set (BIOS file) */
    if (ok && lo && lo->size >= sizeof ng->zoomy) { memcpy(ng->zoomy, lo->data, sizeof ng->zoomy); cart_have_lo = true; }
    for (int i = 0; i < np; i++) free(pt[i].data);
    if (!ok) return false;

    ng->sys = SYS_AES;
    ng->ngh = rd16(ng->prom + 0x108);
    memset(ng->ram, 0, sizeof ng->ram);
    memcpy(ng->ram, ng->prom, ng->prom_size < 0x100000 ? ng->prom_size : 0x100000);
    cart_set_bank(0);
    port_log("cart: %s, NGH %03x, P %u KiB, C %u KiB, V-A %u KiB, V-B %u KiB, M1 %u KiB\n", by_table ? "MAME layout" : "layout by extension", ng->ngh,
             ng->prom_size >> 10, ng->crom_size >> 10, ng->vroma_size >> 10,
             ng->vromb == ng->vroma ? 0 : ng->vromb_size >> 10, ng->m1_size >> 10);
    return true;
}

/* bank window $200000-$2FFFFF: for P-ROMs > 1 MiB bank n = offset $100000 + n * 1 MiB */
uint32_t cart_bank_offset(void)
{
    return ng->prom_size <= 0x100000 ? 0 : ng->prom_bank_base;
}

/* standard bank register ($2FFFF0): bank n = offset $100000 + n * 1 MiB, repeated like the address decoding */
void cart_set_bank_base(uint32_t base)
{
    ng->prom_bank_base = base;
    recomp_bank_changed();
}

void cart_set_bank(uint32_t n)
{
    ng->prom_bank = n;
    uint32_t banked = ng->prom_size > 0x100000 ? ng->prom_size - 0x100000 : 0x100000;
    cart_set_bank_base(0x100000 + (n * 0x100000) % (banked < 0x100000 ? 0x100000 : banked));
}

/* id for cache paths (like disc_id for CDs): FNV-1a over the P-ROM */
uint32_t cart_id(void)
{
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < ng->prom_size; i++) { h ^= ng->prom[i]; h *= 16777619u; }
    return h;
}
