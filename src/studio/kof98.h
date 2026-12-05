/* KOF Studio: The King of Fighters '98 character data (kof98.c). */
#ifndef STUDIO_KOF98_H
#define STUDIO_KOF98_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define K98_MAX_COLS 32

typedef struct {
    int16_t  x, y;          /* top left of the frame relative to the character's origin (feet), art faces left */
    uint16_t frame;         /* sprite map number */
    uint16_t flags;         /* top 6 bits of the frame word (flip bits) */
    uint32_t rom;           /* P-ROM offset of the entry */
} K98Graphic;

typedef struct {
    uint8_t  b[6];          /* raw step: byte 0 = duration - 1 (show) or command (>= $80) */
    uint32_t rom;
} K98Step;

typedef struct {
    bool     ok;
    uint8_t  pal, format, cols, rows;
    uint32_t rom;
    uint32_t tile[K98_MAX_COLS][32];   /* 0xFFFFFFFF = empty cell */
} K98Frame;

bool        k98_open(void);                 /* finds the tables in the loaded P-ROM; false if not KOF98 */
int         k98_char_count(void);
int         k98_anim_count(int c);
uint32_t    k98_script(int c, int anim);    /* P-ROM offset, 0 if none */
int         k98_steps(int c, int anim, K98Step *out, int max);
bool        k98_graphic(int c, int g, K98Graphic *out);
bool        k98_frame(int c, int frame, K98Frame *out);
void        k98_draw(const K98Frame *f, const K98Graphic *g, const uint16_t *pal, uint32_t *img, int w, int h,
                     int ox, int oy, bool flip);
const char *k98_op_name(uint8_t b0);

/* step fields */
static inline int  k98_step_frames(const K98Step *s) { return s->b[0] + 1; }
static inline int  k98_step_graphic(const K98Step *s) { return s->b[2] << 8 | s->b[3]; }
/* box command: slot (0 attack, 1-3 body), type, centre x/y, half width/height (art facing left) */
static inline int  k98_box_slot(const K98Step *s) { return s->b[1] & 3; }
static inline int  k98_box_type(const K98Step *s) { return s->b[1] >> 2; }

#ifdef __cplusplus
}
#endif
#endif
