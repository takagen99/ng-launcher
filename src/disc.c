/* Disc access for Neo Geo CD images: CHD (libchdr) or CUE/BIN. Track 1 = MODE1/2352 with ISO9660, further
 * tracks = CD-DA. Internally the image's "physical frames" are used (2352 bytes per frame). */
#include "ngcd.h"
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <libchdr/chd.h>

#define RAW 2352
#define MAX_TRACKS 99

/* source */
static FILE *bin;
static chd_file *chd;
static uint8_t *hunkbuf;
static uint32_t hunk_bytes, frames_per_hunk, cached_hunk = 0xFFFFFFFF;

/* tracks: physical start (INDEX 01) and length in frames */
static int ntracks;
static uint32_t track_start[MAX_TRACKS + 2], track_len[MAX_TRACKS + 2];
static uint32_t track_lba[MAX_TRACKS + 2];   /* disc positions, without CHD hunk padding */
static bool track_audio[MAX_TRACKS + 2];

typedef struct { char name[16]; uint32_t lba, size; } DirEnt;
static DirEnt *dir;
static int ndir, dircap;
static uint32_t root_lba, root_size;

/* ---------- raw access ------------------------------------------------- */
static bool read_frame(uint32_t frame, uint8_t *out /* 2352 */)
{
    if (chd) {
        uint32_t h = frame / frames_per_hunk;
        if (h != cached_hunk) {
            if (chd_read(chd, h, hunkbuf) != CHDERR_NONE) return false;
            cached_hunk = h;
        }
        memcpy(out, hunkbuf + (frame % frames_per_hunk) * (RAW + 96), RAW);
        return true;
    }
    if (fseek(bin, (long)frame * RAW, SEEK_SET)) return false;
    return fread(out, 1, RAW, bin) == RAW;
}

static uint32_t bin_frames(void)
{
    if (fseek(bin, 0, SEEK_END)) return 0;
    long bytes = ftell(bin);
    return bytes > 0 ? (uint32_t)(bytes / RAW) : 0;
}

bool disc_read_sector(uint32_t lba, uint8_t *out /* 2048 */)
{
    uint8_t f[RAW];
    if (lba >= track_len[1] || !read_frame(track_start[1] + lba, f)) return false;
    memcpy(out, f + 16, 2048);
    return true;
}

/* ---------- CUE/BIN ------------------------------------------------------ */
static uint32_t msf_to_lba(int m, int s, int f) { return (uint32_t)((m * 60 + s) * 75 + f); }

static bool open_cue(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char line[512], binpath[1024] = "";
    int cur = 0;
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (isspace((unsigned char)*p)) p++;
        if (!strncmp(p, "FILE", 4)) {
            char *q1 = strchr(p, '"'), *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
            if (q1 && q2 && !binpath[0]) {
                const char *slash = strrchr(path, '/');
                size_t dl = slash ? (size_t)(slash - path + 1) : 0;
                snprintf(binpath, sizeof binpath, "%.*s%.*s", (int)dl, path, (int)(q2 - q1 - 1), q1 + 1);
            }
        } else if (!strncmp(p, "TRACK", 5)) {
            cur = atoi(p + 5);
            if (cur > 0 && cur <= MAX_TRACKS) track_audio[cur] = strstr(p, "AUDIO") != NULL;
        } else if (!strncmp(p, "INDEX 01", 8) && cur > 0 && cur <= MAX_TRACKS) {
            int m, s, fr;
            if (sscanf(p + 8, "%d:%d:%d", &m, &s, &fr) == 3) {
                track_start[cur] = msf_to_lba(m, s, fr);
                if (cur > ntracks) ntracks = cur;
            }
        }
    }
    fclose(f);
    if (!binpath[0] || !(bin = fopen(binpath, "rb"))) return false;
    uint32_t total = bin_frames();
    for (int t = 1; t <= ntracks; t++) {
        uint32_t end = t < ntracks ? track_start[t + 1] : total;
        if (end > total || end <= track_start[t]) return false;
        track_lba[t] = track_start[t];
        track_len[t] = end - track_start[t];
    }
    return true;
}

/* ---------- CHD ---------------------------------------------------------- */
static bool open_chd(const char *path)
{
    if (chd_open(path, CHD_OPEN_READ, NULL, &chd) != CHDERR_NONE) { chd = NULL; return false; }
    const chd_header *h = chd_get_header(chd);
    hunk_bytes = h->hunkbytes;
    frames_per_hunk = hunk_bytes / (RAW + 96);
    hunkbuf = malloc(hunk_bytes);

    uint32_t phys = 0, lba = 0;
    for (int idx = 0; idx < MAX_TRACKS; idx++) {
        char meta[256];
        uint32_t len = 0;
        if (chd_get_metadata(chd, CDROM_TRACK_METADATA2_TAG, (uint32_t)idx, meta, sizeof meta - 1, &len, NULL, NULL) != CHDERR_NONE &&
            chd_get_metadata(chd, CDROM_TRACK_METADATA_TAG, (uint32_t)idx, meta, sizeof meta - 1, &len, NULL, NULL) != CHDERR_NONE)
            break;
        meta[len < sizeof meta ? len : sizeof meta - 1] = 0;
        int tn = 0, frames = 0, pregap = 0;
        char type[32] = "", pgtype[32] = "";
        const char *p;
        if ((p = strstr(meta, "TRACK:"))) tn = atoi(p + 6);
        if ((p = strstr(meta, "FRAMES:"))) frames = atoi(p + 7);
        if ((p = strstr(meta, "PREGAP:"))) pregap = atoi(p + 7);
        if ((p = strstr(meta, " TYPE:"))) sscanf(p + 6, "%31s", type);
        if ((p = strstr(meta, "PGTYPE:"))) sscanf(p + 7, "%31s", pgtype);
        if (tn != idx + 1 || frames <= 0 || pregap < 0) return false;
        int in_image_pregap = (pgtype[0] == 'V') ? pregap : 0;   /* pregap is in the image */
        uint32_t padded = ((uint32_t)frames + 3) & ~3u;
        if (in_image_pregap >= frames || padded > UINT32_MAX - phys ||
            (uint64_t)lba + pregap + frames - in_image_pregap > UINT32_MAX) return false;
        track_start[tn] = phys + (uint32_t)in_image_pregap;
        track_lba[tn] = lba + (uint32_t)pregap;
        track_len[tn] = (uint32_t)(frames - in_image_pregap);
        track_audio[tn] = !strcmp(type, "AUDIO");
        if (tn > ntracks) ntracks = tn;
        phys += padded;                                           /* tracks padded to 4 frames */
        lba = track_lba[tn] + track_len[tn];
    }
    return ntracks > 0;
}

/* ---------- ISO9660 ------------------------------------------------------ */
static void read_root_dir(void)
{
    uint8_t s[2048];
    if (!disc_read_sector(16, s) || memcmp(s + 1, "CD001", 5)) {
        port_log("error: no ISO9660 in track 1\n");
        return;
    }
    root_lba = s[156 + 2] | s[156 + 3] << 8 | s[156 + 4] << 16 | (uint32_t)s[156 + 5] << 24;
    root_size = s[156 + 10] | s[156 + 11] << 8 | s[156 + 12] << 16 | (uint32_t)s[156 + 13] << 24;
    uint32_t sectors = root_size / 2048 + (root_size % 2048 != 0);
    if (root_lba > track_len[1] || sectors > track_len[1] - root_lba) return;
    for (uint32_t sector = 0; sector < sectors; sector++) {
        if (!disc_read_sector(root_lba + sector, s)) break;
        for (int pos = 0; pos < 2048;) {
            int len = s[pos];
            if (len < 34 || len > 2048 - pos) break;
            uint8_t *r = s + pos;
            int nlen = r[32];
            if (!(r[25] & 2) && nlen > 1 && nlen <= len - 33) {
                if (ndir == dircap) { dircap = dircap ? dircap * 2 : 256; dir = realloc(dir, (size_t)dircap * sizeof *dir); }
                DirEnt *e = &dir[ndir++];
                int k = 0;
                for (; k < nlen && k < 15 && r[33 + k] != ';'; k++) e->name[k] = (char)r[33 + k];
                e->name[k] = 0;
                e->lba = r[2] | r[3] << 8 | r[4] << 16 | (uint32_t)r[5] << 24;
                e->size = r[10] | r[11] << 8 | r[12] << 16 | (uint32_t)r[13] << 24;
            }
            pos += len;
        }
    }
}

bool disc_open(const char *path)
{
    size_t l = strlen(path);
    bool ok;
    if (l > 4 && !strcasecmp(path + l - 4, ".chd")) ok = open_chd(path);
    else if (l > 4 && !strcasecmp(path + l - 4, ".cue")) ok = open_cue(path);
    else {
        ok = (bin = fopen(path, "rb")) != NULL;
        ntracks = 1;
        if (ok) track_len[1] = bin_frames();
    }
    if (!ok) { port_log("cannot open %s\n", path); return false; }
    read_root_dir();
    port_log("Disc: %d tracks, %d files (%s)\n", ntracks, ndir, chd ? "CHD" : "BIN");
    return ndir > 0;
}

int disc_file_count(void) { return ndir; }
const char *disc_file_name(int i) { return i >= 0 && i < ndir ? dir[i].name : NULL; }

static DirEnt *find(const char *name)
{
    for (int i = 0; i < ndir; i++)
        if (!strcasecmp(dir[i].name, name)) return &dir[i];
    return NULL;
}

long disc_file_size(const char *name)
{
    DirEnt *e = find(name);
    return e ? (long)e->size : -1;
}

long disc_read_file(const char *name, uint8_t *dst, long max)
{
    DirEnt *e = find(name);
    if (!e) return -1;
    uint8_t s[2048];
    long n = e->size < (uint32_t)max ? (long)e->size : max;
    for (long off = 0; off < n; off += 2048) {
        if (!disc_read_sector(e->lba + (uint32_t)(off / 2048), s)) return -1;
        long c = n - off < 2048 ? n - off : 2048;
        memcpy(dst + off, s, (size_t)c);
    }
    return n;
}

int disc_track_count(void) { return ntracks; }

void disc_root_info(uint32_t *lba, uint32_t *sectors)
{
    *lba = root_lba;
    *sectors = root_size / 2048 + (root_size % 2048 != 0);
}
uint32_t disc_track_lba(int track)
{
    if (!ntracks || track < 1 || track > ntracks + 1) return 0;
    if (track > ntracks) return track_lba[ntracks] + track_len[ntracks];
    return track_lba[track];
}

bool disc_track_info(int t, uint32_t *lba, uint32_t *frames)
{
    if (t < 1 || t > ntracks || !track_audio[t]) return false;
    *lba = track_start[t];
    *frames = track_len[t];
    return true;
}

/* Reads nframes CD-DA frames from physical frame lba as 16-bit LE stereo. */
size_t disc_read_audio(uint32_t lba, uint32_t nframes, int16_t *out)
{
    uint8_t f[RAW];
    size_t got = 0;
    for (uint32_t i = 0; i < nframes; i++) {
        if (!read_frame(lba + i, f)) break;
        uint8_t *o = (uint8_t *)out + i * RAW;
        if (chd)   /* CHD stores CD-DA big endian */
            for (int k = 0; k < RAW; k += 2) { o[k] = f[k + 1]; o[k + 1] = f[k]; }
        else
            memcpy(o, f, RAW);
        got++;
    }
    return got;
}

/* disc id (for cache paths): FNV-1a over sectors 16..79 of track 1 */
uint32_t disc_id(void)
{
    uint32_t h = 2166136261u;
    uint8_t s[2048];
    for (uint32_t i = 16; i < 80; i++) {
        if (!disc_read_sector(i, s)) break;
        for (int k = 0; k < 2048; k++) { h ^= s[k]; h *= 16777619u; }
    }
    return h;
}
