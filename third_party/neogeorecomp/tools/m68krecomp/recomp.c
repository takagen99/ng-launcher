/*
 * recomp.c — m68krecomp: discovers the 68000 code in a Neo Geo program and
 * system ROM and writes it out as C.
 *
 * Discovery is recursive descent from seeds: the reset/exception vectors
 * of both the system ROM and the cartridge, the four cartridge header
 * entry points the BIOS calls, every static JSR/BSR/JMP target found on
 * the way, and any addresses passed with --entries (typically the list a
 * run wrote with --dump-misses, i.e. targets of computed jumps that only
 * show up at runtime).
 *
 * Each seed becomes one routine: all code reachable from it without
 * leaving through a call, return or jump. A routine can be entered at its
 * seed and at its "resume points": return addresses after calls, loop
 * heads, and the instruction after an SR write. Every such address goes in
 * the dispatch table. Code shared by several routines is emitted in each
 * of them; that costs size, never correctness, because the same address
 * always decodes to the same instructions.
 *
 * docs/recompiler.md describes the output and the execution model.
 */
#include "recomp.h"
#include "romload.h"
#include "m68k.h"
#include "musashi_glue.h"
#include <neogeorecomp/recomp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { F_SEED = 1, F_LABEL = 2, F_WEAK = 4, F_DATA = 8 };   /* NGL: F_WEAK = entry only from the linear sweep,
                                                               F_DATA = target of a data access ($xxxx.l) */

typedef struct {
    const char    *name;
    uint32_t       base, size;
    const uint8_t *data;           /* 68k byte order */
    uint8_t       *flags;          /* per 16-bit word */
    int32_t       *owner;          /* routine that the dispatch table maps the word to */
    insn_t       **cache;
    uint32_t      *visit;
} region_t;

static region_t s_reg[8];
static int s_nreg;
static const char *s_prefix = "";   /* prepended to every emitted symbol */
static int s_exact = 0;
static int s_sweep = 0;     /* NGL: linear sweep behind function ends */
static int s_ram = 0;       /* NGL: RAM snapshot - only from the entries, no scans; also emit the code bytes */
extern int rc_exact;             /* NGL: budget check after every instruction (exact time slices like Musashi) */

static region_t *find(uint32_t a) {
    a &= 0xFFFFFF;
    for (int i = 0; i < s_nreg; i++)
        if (a >= s_reg[i].base && a < s_reg[i].base + s_reg[i].size) return &s_reg[i];
    return NULL;
}

static uint16_t img_read16(uint32_t a, int *ok) {
    region_t *r = find(a);
    if (!r || (a & 1) || a + 1 >= r->base + r->size) { *ok = 0; return 0; }
    const uint8_t *p = r->data + (a - r->base);
    return (uint16_t)((p[0] << 8) | p[1]);
}

static const insn_t *decode_at(uint32_t a) {
    region_t *r = find(a);
    if (!r || (a & 1)) return NULL;
    uint32_t i = (a - r->base) >> 1;
    if (!r->cache[i]) {
        insn_t in;
        if (m68k_decode(a, img_read16, &in)) return NULL;
        r->cache[i] = (insn_t *)malloc(sizeof(insn_t));
        *r->cache[i] = in;
    }
    return r->cache[i];
}

/* ---- Musashi, used here only for disassembly text and cycle counts ---- */

unsigned int m68k_read_disassembler_16(unsigned int a) { int ok = 1; return img_read16(a, &ok); }
unsigned int m68k_read_disassembler_32(unsigned int a) {
    int ok = 1;
    return ((unsigned)img_read16(a, &ok) << 16) | img_read16(a + 2, &ok);
}
/* NGL: sandbox stack for sim_return(): writable window, everything else reads the image, writes outside the
 * window are discarded. */
#define SB_LO 0xF00000u
#define SB_HI 0xF01000u
static uint8_t s_sb[SB_HI - SB_LO];
static int s_sandbox;
static inline int in_sb(unsigned a) { return s_sandbox && (a & 0xFFFFFF) >= SB_LO && (a & 0xFFFFFF) < SB_HI; }
unsigned int m68k_read_memory_8(unsigned int a) {
    if (in_sb(a)) return s_sb[(a & 0xFFFFFF) - SB_LO];
    int ok = 1; return img_read16(a & ~1u, &ok) >> ((a & 1) ? 0 : 8) & 0xFF;
}
unsigned int m68k_read_memory_16(unsigned int a) {
    if (in_sb(a)) return (unsigned)m68k_read_memory_8(a) << 8 | m68k_read_memory_8(a + 1);
    int ok = 1; return img_read16(a, &ok);
}
unsigned int m68k_read_memory_32(unsigned int a) {
    if (in_sb(a)) return m68k_read_memory_16(a) << 16 | m68k_read_memory_16(a + 2);
    return m68k_read_disassembler_32(a);
}
unsigned int m68k_read_immediate_16(unsigned int a) { return m68k_read_memory_16(a); }
unsigned int m68k_read_immediate_32(unsigned int a) { return m68k_read_memory_32(a); }
unsigned int m68k_read_pcrelative_8(unsigned int a) { return m68k_read_memory_8(a); }
unsigned int m68k_read_pcrelative_16(unsigned int a) { return m68k_read_memory_16(a); }
unsigned int m68k_read_pcrelative_32(unsigned int a) { return m68k_read_memory_32(a); }
void m68k_write_memory_8(unsigned int a, unsigned int v) { if (in_sb(a)) s_sb[(a & 0xFFFFFF) - SB_LO] = (uint8_t)v; }
void m68k_write_memory_16(unsigned int a, unsigned int v) { m68k_write_memory_8(a, v >> 8); m68k_write_memory_8(a + 1, v); }
void m68k_write_memory_32(unsigned int a, unsigned int v) { m68k_write_memory_16(a, v >> 16); m68k_write_memory_16(a + 2, v); }

int rc_base_cycles(uint16_t opcode) { return mus_base_cycles(opcode); }

/* ---- discovery ---- */

static size_t s_inline_calls;
static size_t s_inline_ptrs;     /* NGL: code pointers in inline data */
static size_t s_ret_const;       /* NGL: continuation from constant addi/addq #n,(a7) */
static size_t s_noreturn;        /* NGL: calls that never return */
static size_t s_interior;        /* NGL: entries in the middle of instructions of strong routines */
static size_t s_unrolled_back;
static size_t s_selfrel;         /* NGL: targets from self-relative offset tables */   /* NGL: backward jumps into unrolled
                                                                                           sequences */
static uint32_t *s_work;
static size_t s_nwork, s_capwork;

static void add_seed(uint32_t a) {
    a &= 0xFFFFFF;
    region_t *r = find(a);
    if (!r || (a & 1)) return;
    uint8_t *f = &r->flags[(a - r->base) >> 1];
    /* NGL: a real reference to an already weak entry makes it strong (KOF '99: the linear sweep marked $A6000
     * weak before `move.l #$A6000,(a4)` was explored; a misdecode inside its operand then owned its code).
     * Weak sources call add_seed only for new entries. */
    if (*f & F_SEED) { *f &= (uint8_t)~F_WEAK; return; }
    *f |= F_SEED;
    if (s_nwork == s_capwork) {
        s_capwork = s_capwork ? s_capwork * 2 : 4096;
        s_work = (uint32_t *)realloc(s_work, s_capwork * sizeof(uint32_t));
    }
    s_work[s_nwork++] = a;
}

static void mark_label(uint32_t a) {
    region_t *r = find(a);
    if (r && !(a & 1)) r->flags[(a - r->base) >> 1] |= F_LABEL;
}

typedef struct { uint32_t seed; uint32_t *addrs; int n; } routine_t;
#define ROUTINE_MAX 16384   /* NGL: instructions per emitted function (exact mode), see the split in generate() */
static routine_t *s_rt;
static int s_nrt, s_caprt;
static uint32_t s_gen;

static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

/* Would `a` make sense as the start of code? Follows fall-through for up
 * to 256 instructions and accepts on reaching a return or jump. Rejects
 * illegal/line-A/line-F opcodes and `ori.b #0,d0` (the decode of zeroed
 * data, which no assembler emits). Used to vet addresses that code only
 * takes the address of, which may be data. */
static int ret_modifier(uint32_t t);
static int inline_continuation(uint32_t t, uint32_t next, uint32_t *r, int *by_const);
static int sim_return(uint32_t t, uint32_t next, uint32_t *ret);
static int static_target(const ea_t *e, uint32_t *t);

/* NGL: routine does not return to its caller - the first instruction removes the return address (movem.l
 * (a7)+,<one register> / addq.l #4,a7 / move.l (a7)+,Dn) and it is not an inline-parameter case; the routine
 * returns via rts to the caller's caller (Ragnagard $0E8E: task end, data behind it; verified with REA/Rizin
 * and the plausible diagnostics). */
static int noreturn_call(uint32_t t) {
    const insn_t *in = decode_at(t);
    if (!in) return 0;
    int pops = 0;
    if (in->op == OP_MOVEM_TO_REG && in->size == 4 && in->src.mode == EA_POSTINC && in->src.reg == 7) {
        uint16_t m = in->reglist; int n = 0; while (m) { n += m & 1; m >>= 1; }
        pops = n == 1;
    } else if (in->op == OP_ADDQ && in->size == 4 && in->dst.mode == EA_AN && in->dst.reg == 7 && in->data == 4) pops = 1;
    else if (in->op == OP_MOVE && in->size == 4 && in->src.mode == EA_POSTINC && in->src.reg == 7 && in->dst.mode == EA_DN) pops = 1;
    return pops && !ret_modifier(t);
}

static long s_zero_runs;   /* NGL: skipped zero runs (diagnostics) */

static int plausible_code(uint32_t a) {
    /* NGL: 2048 instead of 256 instructions up to the first rts/jmp/bra - AoF3 $042558 is a straight
     * initialisation block of 356 instructions, reachable only through an object pointer. Diagnostics:
     * NGL_PLAUSIBLE_DEBUG=addr reports where and why addr is rejected. */
    static long dbg = -2;
    if (dbg == -2) { const char *e = getenv("NGL_PLAUSIBLE_DEBUG"); dbg = e ? strtol(e, NULL, 16) : -1; }
    int dz = (long)a == dbg;
    for (int i = 0; i < 2048; i++) {
        const insn_t *in = decode_at(a);
        if (!in) { if (dz) fprintf(stderr, "[plausible] not decodable at %06X\n", a); return 0; }
        if (in->op == OP_ILLEGAL || in->op == OP_LINEA || in->op == OP_LINEF) { if (dz) fprintf(stderr, "[plausible] illegal/line-A/F at %06X\n", a); return 0; }
        if (in->opcode == 0x0000 && in->src.value == 0) { if (dz) fprintf(stderr, "[plausible] ori.b #0,d0 at %06X\n", a); return 0; }
        switch (in->op) {
        case OP_RTS: case OP_RTE: case OP_RTR: case OP_JMP: case OP_BRA: return 1;
        default: break;
        }
        if (in->op == OP_JSR || in->op == OP_BSR) {    /* NGL: keep checking past inline parameters */
            uint32_t t, r, nx = a + (uint32_t)in->len;
            int known = in->op == OP_BSR ? (t = in->target, 1) : static_target(&in->src, &t);
            int bc;
            if (known && inline_continuation(t, nx, &r, &bc) && r != nx) { a = r; continue; }
            if (known && noreturn_call(t)) return 1;      /* NGL: a call that never returns ends the path */
        }
        a += (uint32_t)in->len;
    }
    if (dz) fprintf(stderr, "[plausible] 2048 instructions without an end, last %06X\n", a);
    return 0;
}

/* Candidate code pointers: the task/coroutine style Neo Geo games use
 * stores resume addresses with `lea (next,pc),a1` or `move.l #next,...`
 * and later reaches them with `jmp (a0)`. */
static void note_code_pointer(uint32_t t) {
    t &= 0xFFFFFF;
    region_t *r = find(t);
    if (!r || (t & 1)) return;
    if (r->flags[(t - r->base) >> 1] & F_SEED) {           /* NGL: a real reference makes a weak entry strong */
        r->flags[(t - r->base) >> 1] &= (uint8_t)~F_WEAK;
        return;
    }
    if (t < 0x200 && r->base == 0) return;    /* vectors and cartridge header */
    if (plausible_code(t)) add_seed(t);
}

/* ---- jump tables ----
 * The three shapes 68000 code uses for switch statements; every entry is
 * vetted by plausible_code(), and a scan stops at the first entry that is
 * not code, so a misread table costs nothing. */

static uint16_t rd16(uint32_t a) { int ok = 1; return img_read16(a, &ok); }
static uint32_t rd32(uint32_t a);

/* movea.l tbl(pc,d0.w),a0 ; jmp (a0)   -- absolute pointers */
static void scan_long_table(uint32_t t) {
    for (int k = 0; k < 256; k++) {
        uint32_t v = rd32(t + 4u * k) & 0xFFFFFF;
        region_t *r = find(v);
        if (!r || (v & 1) || !plausible_code(v)) break;
        add_seed(v);
    }
}

/* move.w tbl(pc,d0.w),d0 ; jmp base(pc,d0.w)   -- 16-bit offsets from base */
static void scan_word_table(uint32_t t, uint32_t base) {
    for (int k = 0; k < 256; k++) {
        uint32_t v = (base + (uint32_t)(int32_t)(int16_t)rd16(t + 2u * k)) & 0xFFFFFF;
        if (!find(v) || (v & 1) || !plausible_code(v)) break;
        add_seed(v);
    }
}

/* jmp tbl(pc,d0.w) into a run of bra/jmp instructions -- the landing
 * addresses are the branch instructions themselves */
static void scan_branch_table(uint32_t t) {
    /* NGL: fixed-size slots (size of the first bra/jmp entry). Empty slots are often encoded as `rts` (+
     * `nop` padding) and also appear in the middle of the table (AoF2 $021362) - they count as an entry
     * instead of ending the scan. */
    uint32_t slot = 0, first = 0;
    for (int k = 0; k < 4 && !slot; k++) {
        const insn_t *in = decode_at(t + 2u * k);
        if (in && (in->op == OP_BRA || in->op == OP_JMP)) { slot = (uint32_t)in->len; first = 2u * k; }
    }
    if (slot && first) {
        /* Slots before the first bra/jmp contain code (AoF2 $0F601A: `movea.l (a7)+,a6; rts`): seed the base,
           keep scanning the table from the first jump slot */
        if (plausible_code(t)) add_seed(t);
        t += first;
    }
    if (slot) {
        for (int k = 0; k < 256; k++, t += slot) {
            const insn_t *in = decode_at(t);
            if (!in) break;
            if (in->op == OP_BRA || in->op == OP_JMP) { if ((uint32_t)in->len != slot) break; }
            else if ((in->op == OP_RTS || in->op == OP_NOP) && in->len <= slot) {
                /* empty slot: rts or nop, the rest is padding (nop) - Street Slam $12250: `nop; nop` */
                int ok = 1;
                for (uint32_t f = (uint32_t)in->len; f < slot && ok; f += 2) {
                    const insn_t *pad = decode_at(t + f);
                    ok = pad && pad->op == OP_NOP;
                }
                if (!ok) break;
            } else break;
            add_seed(t);
        }
        return;
    }
    /* NGL: no bra/jmp grid - computed jump into an instruction sequence (e.g. unrolled loop, "Duff's device",
     * AoF2 $005760). Seeding the base is enough: in exact mode every instruction of the traversed sequence
     * becomes an entry point. */
    if (plausible_code(t)) add_seed(t);
}

/* NGL: `lea X(pc),An; suba.w Dn,An; jsr/jmp (An)` - backward jump from X into an unrolled sequence of
 * identical instructions ending at X (3 Count Bout $032F1C: `move.w d2,(a0)+` x 8, then `rts` at X). Data
 * often precedes the sequence, so only go back as far as identical instructions of equal length continue (at
 * least two) and seed their start - in exact mode every instruction of the sequence becomes an entry point. */
static int same_words(uint32_t a, uint32_t b, uint32_t len) {
    for (uint32_t k = 0; k < len; k += 2) if (rd16(a + k) != rd16(b + k)) return 0;
    return 1;
}
static void scan_unrolled_back(uint32_t t) {
    if (plausible_code(t)) add_seed(t);
    for (uint32_t L = 2; L <= 6; L += 2) {
        const insn_t *x = decode_at(t - L), *y = decode_at(t - 2 * L);
        if (!x || !y || (uint32_t)x->len != L || (uint32_t)y->len != L || !same_words(t - L, t - 2 * L, L)) continue;
        uint32_t e = t;
        for (int k = 0; k < 1024 && find(e - L); k++) {
            const insn_t *in = decode_at(e - L);
            if (!in || (uint32_t)in->len != L || !same_words(e - L, t - L, L)) break;
            e -= L;
        }
        add_seed(e);
        s_unrolled_back++;
        return;
    }
}

/* NGL: self-relative word offset table - target = table start + offset. Forms (KOF '98 and others):
 *   lea T(pc),a0; adda.w (a0,d0.w),a0; jsr (a0)                                ($0353E2)
 *   lea T(pc),a0; move.w (a0,d0.w),d0; lea (a0,d0.w),a0; jmp (a0)              ($0318D8)
 *   lea T(pc),a0; adda.w T(pc,d0.w),a0; jmp (a0)                               (Ironclad $009E9C)
 *   lea T(pc),a1; moveq #0,d1; move.w 0(a1,d0.w),d1; adda.l d1,a1; jsr (a1)    (KOF '95 $0520CA)
 * The handlers usually follow the table directly: it ends at the smallest target at the latest. */
static void scan_selfrel_table(uint32_t t) {
    uint32_t end = t + 2u * 256;
    for (uint32_t a = t; a + 2 <= end; a += 2) {
        uint32_t v = (t + (uint32_t)(int32_t)(int16_t)rd16(a)) & 0xFFFFFF;
        if (!find(v) || (v & 1) || v <= a || !plausible_code(v)) break;
        if (v < end) end = v;
        add_seed(v);
        s_selfrel++;
    }
}

/* NGL: threaded code - `lea B(pc),An` ... `move.w (Am)+,Dn; jmp (An,Dn.w)`: the handlers live at B + a word
 * from script data (Ironclad: B = $4DE6, scripts via the pointer at $25000, verified with REA/Ghidra). The
 * scripts cannot be parsed statically (operands differ per handler), hence brute force: every 16-bit word of
 * the image is a possible offset; B + word only becomes an entry if the code from there ends in exactly the
 * same dispatch instruction. Such entries are weak (F_WEAK) and own no code that a real routine also
 * contains. */
typedef struct { uint32_t base; uint16_t w0, w1; } thr_t;
static thr_t s_thr[64]; static int s_nthr;
static size_t s_thr_seeds;
static void note_threaded(uint32_t base, uint32_t at) {
    uint16_t w0 = rd16(at), w1 = rd16(at + 2);
    for (int i = 0; i < s_nthr; i++) if (s_thr[i].base == base && s_thr[i].w0 == w0 && s_thr[i].w1 == w1) return;
    if (s_nthr < 64) s_thr[s_nthr++] = (thr_t){ base, w0, w1 };
}
static int ends_in_dispatch(uint32_t v, const thr_t *t) {
    for (int i = 0; i < 96; i++) {
        if (!find(v) || (v & 1)) return 0;
        if (rd16(v) == t->w0 && rd16(v + 2) == t->w1) return 1;
        const insn_t *in = decode_at(v);
        if (!in) return 0;
        switch (in->op) {
        case OP_BRA: v = in->target; continue;           /* shared tail of a handler */
        case OP_RTS: case OP_RTE: case OP_RTR: case OP_JMP: case OP_ILLEGAL: case OP_LINEA: case OP_LINEF:
        case OP_STOP: return 0;
        default: break;
        }
        if (in->opcode == 0x0000 && in->src.value == 0) return 0;
        v += (uint32_t)in->len;
    }
    return 0;
}
static void scan_threaded(void) {
    for (int k = 0; k < s_nthr; k++) {
        const thr_t *t = &s_thr[k];
        for (int ri = 0; ri < s_nreg; ri++) {
            region_t *r = &s_reg[ri];
            for (uint32_t off = 0; off + 2 <= r->size; off += 2) {
                uint32_t v = (t->base + (uint32_t)(int32_t)(int16_t)rd16(r->base + off)) & 0xFFFFFF;
                region_t *vr = find(v);
                if (!vr || (v & 1) || (vr->flags[(v - vr->base) >> 1] & F_SEED)) continue;
                if (!ends_in_dispatch(v, t)) continue;
                add_seed(v);
                vr->flags[(v - vr->base) >> 1] |= F_WEAK;
                s_thr_seeds++;
            }
        }
    }
}

/* NGL: jump tables with 4-byte slots whose base the caller passes in An (Pleasure Goal $0BD23E: `jmp
 * 0(a1,d1.w)`, a1 from the caller, variant a1 + $100; verified with REA/Rizin). The base is unknown at the
 * jump site, hence brute force: runs of at least four valid slots (`rts; nop`, `jmp d16(pc)`, `bra.w`)
 * anywhere in the image - every slot becomes a weak entry. */
static size_t s_slot_seeds;
static int slot_ok(uint32_t a) {
    uint16_t w = rd16(a), w2 = rd16(a + 2);
    if (w == 0x4E75 && w2 == 0x4E71) return 1;            /* rts; nop */
    if ((w == 0x4EFA || w == 0x6000) && !(w2 & 1)) {       /* jmp d16(pc) / bra.w */
        uint32_t t = (a + 2 + (uint32_t)(int32_t)(int16_t)w2) & 0xFFFFFF;
        return find(t) != NULL;
    }
    return 0;
}
static void scan_slot_tables(void) {
    for (int ri = 0; ri < s_nreg; ri++) {
        region_t *r = &s_reg[ri];
        for (uint32_t off = 0; off + 4 <= r->size; ) {
            uint32_t a = r->base + off, n = 0;
            while (off + 4 * (n + 1) <= r->size && slot_ok(a + 4 * n)) n++;
            if (n >= 4) {
                for (uint32_t k = 0; k < n; k++) {
                    uint32_t v = a + 4 * k;
                    if (r->flags[(v - r->base) >> 1] & F_SEED) continue;
                    add_seed(v);
                    r->flags[(v - r->base) >> 1] |= F_WEAK;
                    s_slot_seeds++;
                }
                off += 4 * n;
            } else off += 2;
        }
    }
}

/* NGL: offset table T with a separate base B, the result is stored instead of jumped to (Samurai Shodown III
 * $069FB2: lea $85DA2.l,a0; move.w 0(a0,d0.w),d0; lea $6A056(pc),a0; adda.w d0,a0; jsr $12BA2 - object with
 * handler B + T[i]; verified with REA/Rizin and a runtime watch). */
static size_t s_offtab_seeds;
static void scan_offset_table(uint32_t t, uint32_t b) {
    for (int k = 0; k < 256; k++) {
        if (!find(t + 2u * k)) break;
        uint32_t v = (b + (uint32_t)(int32_t)(int16_t)rd16(t + 2u * k)) & 0xFFFFFF;
        region_t *vr = find(v);
        if (!vr || (v & 1) || !plausible_code(v)) break;
        if (vr->flags[(v - vr->base) >> 1] & F_SEED) continue;
        add_seed(v);
        vr->flags[(v - vr->base) >> 1] |= F_WEAK;
        s_offtab_seeds++;
    }
}

/* NGL: table of absolute 16-bit addresses - `movea.w T(pc,d0.w),An; jsr/jmp (An)`; movea.w sign-extends, so
 * code below $8000 (Street Slam $4554, $2BB8; verified with REA/Rizin). */
static size_t s_absw_seeds;
static void scan_absword_table(uint32_t t) {
    for (int k = 0; k < 256; k++) {
        if (!find(t + 2u * k)) break;
        uint32_t v = (uint32_t)(int32_t)(int16_t)rd16(t + 2u * k) & 0xFFFFFF;
        region_t *vr = find(v);
        if (!vr || (v & 1) || !plausible_code(v)) break;
        if (vr->flags[(v - vr->base) >> 1] & F_SEED) continue;
        add_seed(v);
        vr->flags[(v - vr->base) >> 1] |= F_WEAK;
        s_absw_seeds++;
    }
}

static int static_target(const ea_t *e, uint32_t *t) {
    if (e->mode == EA_ABS || e->mode == EA_PCD16) { *t = e->value & 0xFFFFFF; return 1; }
    return 0;
}

/* ---- NGL: subroutines with inline parameters ---- Some routines read data behind their call site and return
 * past it (AoF2 $0007E8: list of offset/value pairs up to a negative word, 89 call sites). Statically this
 * looks like code after the jsr. Detection: the routine reads a longword from (A7)/d(A7) and later writes one
 * back there. It is then executed per call site in a sandbox (Musashi, image read-only, own stack); the
 * address it returns to is the continuation. */
static int is_sp_slot(const ea_t *e) { return (e->mode == EA_D16 || e->mode == EA_IND) && e->reg == 7; }

/* NGL: constant shift of the return address (addi/addq #n,(a7) as the only change) - Ragnagard $0BD4: movea.l
 * (a7),a1 ... addi.l #$E,(a7); 0 = no such constant */
static uint32_t s_ret_adj_t = 0xFFFFFFFF; static int32_t s_ret_adj;
static int ret_modifier(uint32_t t) {
    static uint32_t cache_a[4096]; static int8_t cache_v[4096];
    uint32_t h = (t >> 1) & 4095;
    if (cache_a[h] == t + 1 && s_ret_adj_t == t) return cache_v[h];
    int rd = 0, wr = 0, adj_ok = 1; int32_t adj = 0;
    uint8_t alias = 0;                 /* NGL: An = A7 + d (lea d(a7),An), ADK $03D510 */
    /* NGL: bounded search across both arms of conditional branches instead of only linearly - Ninja Commando
     * $C080 branches via beq.w into the actual routine $A68E (movea.l (sp)+,a0 ... jmp (a0)). Only a pre-
     * filter: sim_return confirms every case by execution. */
    uint32_t work[64], seen[256]; int nw = 0, ns = 0;
    work[nw++] = t;
#define SLOT(e) (is_sp_slot(e) || (((e)->mode == EA_IND || (e)->mode == EA_D16) && (alias >> ((e)->reg & 7) & 1)))
    while (nw && ns < 256 && !(rd && wr)) {
        uint32_t a = work[--nw];
        for (int i = 0; i < 64 && ns < 256; i++) {
            int dup = 0;
            for (int k = 0; k < ns && !dup; k++) dup = seen[k] == a;
            if (dup) break;
            seen[ns++] = a;
            const insn_t *in = decode_at(a);
            if (!in) break;
            if ((in->op == OP_MOVE || in->op == OP_MOVEA) && in->size == 4 &&
                (SLOT(&in->src) || (in->src.mode == EA_POSTINC && in->src.reg == 7))) rd = 1;
            if (rd && (in->op == OP_MOVE || in->op == OP_ADDQ || in->op == OP_ADD || in->op == OP_ADDA ||
                       in->op == OP_ADDI) &&
                in->size == 4 && SLOT(&in->dst)) {
                wr = 1;
                int32_t v = (in->op == OP_ADDQ || in->op == OP_ADDI) && in->src.mode == EA_IMM ? (int32_t)in->src.value :
                            in->op == OP_ADDQ ? (int32_t)in->data : 0;
                if (!v || (adj && adj != v)) adj_ok = 0; else adj = v;
            }
            /* variant "pop the return address, jump past it" (AoF2 $000768) */
            if (rd && in->op == OP_JMP && (in->src.mode == EA_IND || in->src.mode == EA_D16) && in->src.reg != 7) { wr = 1; adj_ok = 0; }
            if (in->op == OP_LEA && (in->src.mode == EA_D16 || in->src.mode == EA_IND) && in->src.reg == 7)
                alias |= (uint8_t)(1u << (in->dst.reg & 7));
            else if ((in->op == OP_LEA || in->op == OP_MOVEA) && (in->dst.reg & 7) != 7)
                alias &= (uint8_t)~(1u << (in->dst.reg & 7));
            /* follow static jmp targets like bra (Over Top: jsr $3648 -> vector jmp $3DD2.l -> text routine) */
            if (in->op == OP_JMP) { uint32_t jt; if (static_target(&in->src, &jt)) { a = jt; continue; } break; }
            if (in->op == OP_RTS || in->op == OP_RTE) break;
            if (in->op == OP_BRA) { a = in->target; continue; }
            if ((in->op == OP_BCC || in->op == OP_DBCC) && nw < 64) work[nw++] = in->target;
            a += (uint32_t)in->len;
        }
    }
#undef SLOT
    cache_a[h] = t + 1; cache_v[h] = (int8_t)(rd && wr);
    s_ret_adj_t = t; s_ret_adj = (rd && wr && adj_ok && adj > 0 && adj < 0x400 && !(adj & 1)) ? adj : 0;
    return rd && wr;
}

static int sim_return(uint32_t t, uint32_t next, uint32_t *ret) {
    static int inited;
    if (!inited) { inited = 1; m68k_init(); m68k_set_cpu_type(M68K_CPU_TYPE_68000); }
    s_sandbox = 1;
    memset(s_sb, 0, sizeof s_sb);
    m68k_pulse_reset();
    for (int r = 0; r < 8; r++) { m68k_set_reg(M68K_REG_D0 + r, 0); if (r < 7) m68k_set_reg(M68K_REG_A0 + r, 0); }
    uint32_t sp0 = SB_HI - 0x100;
    m68k_set_reg(M68K_REG_SR, 0x2700);
    m68k_set_reg(M68K_REG_A7, sp0 - 4);
    m68k_write_memory_32(sp0 - 4, next);
    m68k_set_reg(M68K_REG_PC, t);
    int ok = 0;
    /* NGL: return addresses of internal calls - an rts there is not a continuation past inline data, even if
     * the called routine lies in the window behind the call site (Gowcaizer: bsr $8562 at $84E8, containing
     * jsr $2A82 with return address $856A) */
    uint32_t inner[32]; int ninner = 0;
    for (int i = 0; i < 20000; i++) {
        uint32_t pc0 = m68k_get_reg(NULL, M68K_REG_PC) & 0xFFFFFF;
        const insn_t *cur = decode_at(pc0);
        if (cur && (cur->op == OP_JSR || cur->op == OP_BSR) && ninner < 32) inner[ninner++] = pc0 + (uint32_t)cur->len;
        int xfer = cur && (cur->op == OP_RTS || cur->op == OP_RTR || cur->op == OP_JMP);
        /* NGL: exceptions (trap = the game's task switch, Gowcaizer $856E/$8576) cannot be reproduced by the
         * sandbox - the trap handler switches stacks, the simulation ended up somewhere and produced a wrong
         * continuation. No verdict; the normal return to the call site applies. */
        if (cur && (cur->op == OP_TRAP || cur->op == OP_TRAPV || cur->op == OP_ILLEGAL || cur->op == OP_LINEA ||
                    cur->op == OP_LINEF || cur->op == OP_STOP || cur->op == OP_CHK)) break;
        m68k_execute(1);
        uint32_t pc = m68k_get_reg(NULL, M68K_REG_PC) & 0xFFFFFF, sp = m68k_get_reg(NULL, M68K_REG_A7);
        /* Return: jump instruction, stack back at call depth, target behind the call site (internal bsr/rts
           of the routine land inside the routine itself, not there) */
        /* NGL: a return exactly to the call site counts regardless of stack depth - C helper routines replace
         * the return address with their result (Power Spikes II $AF1D0: movea.l (a7),a0; move.l d0,(a7); jmp
         * (a0)). Previously the simulation ran on into the caller, and a later return was taken as a
         * continuation past "inline data". */
        if (xfer && pc == next) { *ret = pc; ok = 1; break; }
        int internal = 0;
        for (int k = 0; k < ninner && !internal; k++) internal = inner[k] == pc;
        if (xfer && !internal && sp >= sp0 && pc >= next && pc < next + 0x400) { *ret = pc; ok = !(pc & 1) && find(pc) != NULL; break; }
        if (sp > sp0 + 0x40) break;                /* stack unwound further than possible: no verdict */
        if ((pc & 1) || !find(pc)) break;          /* leaves the program: no verdict */
    }
    s_sandbox = 0;
    return ok;
}

/* NGL: continuation behind a call with inline parameters: simulation, otherwise constant shift of the return
 * address (addi/addq #n,(a7)); 1 = r determined */
static int inline_continuation(uint32_t t, uint32_t next, uint32_t *r, int *by_const) {
    *by_const = 0;
    if (!ret_modifier(t)) return 0;
    int32_t cadj = s_ret_adj;
    if (sim_return(t, next, r)) return 1;
    if (cadj) { *r = next + (uint32_t)cadj; *by_const = 1; return 1; }
    return 0;
}

static void explore(uint32_t seed) {
    s_gen++;
    uint32_t *stack = NULL, *list = NULL;
    size_t nstack = 0, capstack = 0, nlist = 0, caplist = 0;
#define PUSH(v) do { if (nstack == capstack) { capstack = capstack ? capstack * 2 : 256; \
    stack = (uint32_t *)realloc(stack, capstack * 4); } stack[nstack++] = (v); } while (0)
    /* Table bases seen in this routine: what `lea tbl(pc),An` left in each
     * address register, and the last `move.w tbl(pc,Xn),Dn` offset table. */
    uint32_t lea_pc[8] = {0};
    uint32_t lea_back[8] = {0}, lea_fwd[8] = {0};   /* NGL: lea base after suba/adda Dn,An */
    uint32_t self_rel[8] = {0};                     /* NGL: An = T + word from T (self-relative table) */
    uint32_t absw_tab[8] = {0};                     /* NGL: An = word from T (movea.w T(pc,Dn),An) */
    uint32_t dword_tab[8] = {0}, dself_rel[8] = {0}; /* NGL: Dn = word from T or T + word from T */
    uint32_t word_table = 0;
    region_t *sr = find(seed);
    const int weak_seed = sr && (sr->flags[(seed - sr->base) >> 1] & (F_WEAK | F_DATA));
    PUSH(seed);
    while (nstack) {
        uint32_t a = stack[--nstack];
        region_t *r = find(a);
        if (!r || (a & 1)) continue;
        uint32_t w = (a - r->base) >> 1;
        if (r->visit[w] == s_gen) continue;
        const insn_t *in = decode_at(a);
        if (!in) continue;
        /* NGL: a zero run (8 zero bytes = ori.b #0,d0 twice) is not code but empty memory - do not include
         * it; the path ends there with a return to the dispatcher (interpreter). KOF 2000: the SMA bank base
         * $62D000 extends past the end of the P-ROM, otherwise one routine ran over ~241000 zero instructions
         * (81 MB of C). Only for weak entries (pointer hit/sweep); entries from the profile stay unchanged. */
        if (weak_seed && in->opcode == 0x0000 && in->src.value == 0 && a + 8 <= r->base + r->size &&
            rd16(a + 4) == 0 && rd16(a + 6) == 0) { s_zero_runs++; continue; }
        r->visit[w] = s_gen;
        if (nlist == caplist) { caplist = caplist ? caplist * 2 : 256; list = (uint32_t *)realloc(list, caplist * 4); }
        list[nlist++] = a;
        uint32_t next = a + (uint32_t)in->len, t;
        if ((in->op == OP_LEA || in->op == OP_PEA) && in->src.mode == EA_PCD16) note_code_pointer(in->src.value);
        if (in->src.mode == EA_IMM && in->size == 4 && (in->op == OP_MOVE || in->op == OP_MOVEA))
            note_code_pointer(in->src.value);
        /* NGL: remember absolute data accesses - such a target is more likely a variable than an entry */
        if (in->op != OP_JMP && in->op != OP_JSR && in->op != OP_LEA && in->op != OP_PEA) {
            const ea_t *eas[2] = { &in->src, &in->dst };
            for (int e = 0; e < 2; e++)
                if (eas[e]->mode == EA_ABS) {
                    region_t *dr = find(eas[e]->value);
                    if (dr) dr->flags[((eas[e]->value & 0xFFFFFF) - dr->base) >> 1] |= F_DATA;
                }
        }
        if (in->op == OP_LEA && in->src.mode == EA_PCD16) {
            lea_pc[in->dst.reg] = in->src.value; lea_back[in->dst.reg] = lea_fwd[in->dst.reg] = self_rel[in->dst.reg] = 0;
        }
        if (in->op == OP_MOVEA && in->size == 2) {
            uint32_t tb = in->src.mode == EA_PCIDX ? (in->src.value & 0xFFFFFF) :
                          (in->src.mode == EA_IDX && lea_pc[in->src.reg & 7]) ? lea_pc[in->src.reg & 7] + in->src.disp : 0;
            absw_tab[in->dst.reg & 7] = tb;
        }
        /* NGL: remember absolute table addresses (lea $xxxx.l,An / movea.l #imm,An) like PC-relative ones */
        if ((in->op == OP_LEA && in->src.mode == EA_ABS) ||
            (in->op == OP_MOVEA && in->size == 4 && in->src.mode == EA_IMM && find(in->src.value))) {
            lea_pc[in->dst.reg & 7] = in->src.value & 0xFFFFFF;
            lea_back[in->dst.reg & 7] = lea_fwd[in->dst.reg & 7] = self_rel[in->dst.reg & 7] = 0;
        }
        if (in->op == OP_ADDA && in->size == 2 && in->src.mode == EA_IDX && (in->dst.reg & 7) == in->src.reg &&
            lea_pc[in->src.reg])
            self_rel[in->src.reg] = lea_pc[in->src.reg] + in->src.disp;
        /* lea T(pc),a0; adda.w T(pc,d0.w),a0; jmp (a0)   (Ironclad $009E9C) */
        if (in->op == OP_ADDA && in->size == 2 && in->src.mode == EA_PCIDX &&
            lea_pc[in->dst.reg & 7] == (in->src.value & 0xFFFFFF))
            self_rel[in->dst.reg & 7] = in->src.value & 0xFFFFFF;
        if (in->op == OP_LEA && in->src.mode == EA_IDX && lea_pc[in->src.reg] && word_table &&
            word_table == lea_pc[in->src.reg] + in->src.disp)
            self_rel[in->dst.reg & 7] = word_table;
        if (in->op == OP_ADDA && in->size == 2 && in->src.mode == EA_DN && lea_pc[in->dst.reg & 7] &&
            dword_tab[in->src.reg & 7] && dword_tab[in->src.reg & 7] != lea_pc[in->dst.reg & 7])
            scan_offset_table(dword_tab[in->src.reg & 7], lea_pc[in->dst.reg & 7]);
        /* self-relative via a data register: move.w 0(a1,d0.w),d1; adda.l d1,a1; jsr (a1) (KOF '95 $0520D2) */
        if (in->op == OP_ADDA && in->src.mode == EA_DN && lea_pc[in->dst.reg & 7] &&
            dword_tab[in->src.reg & 7] == lea_pc[in->dst.reg & 7])
            self_rel[in->dst.reg & 7] = lea_pc[in->dst.reg & 7];
        if ((in->op == OP_SUBA || in->op == OP_ADDA) && in->src.mode == EA_DN && lea_pc[in->dst.reg & 7]) {
            int an = in->dst.reg & 7;
            if (in->op == OP_SUBA) lea_back[an] = lea_pc[an]; else lea_fwd[an] = lea_pc[an];
        }
        if ((in->op == OP_MOVE || in->op == OP_MOVEA) && in->size == 4) {
            if (in->src.mode == EA_PCIDX) scan_long_table(in->src.value);
            if (in->src.mode == EA_IDX && lea_pc[in->src.reg]) scan_long_table(lea_pc[in->src.reg] + in->src.disp);
        }
        if (in->op == OP_MOVE && in->size == 2 && in->dst.mode == EA_DN) {
            if (in->src.mode == EA_PCIDX) word_table = in->src.value;
            if (in->src.mode == EA_IDX && lea_pc[in->src.reg]) word_table = lea_pc[in->src.reg] + in->src.disp;
            dword_tab[in->dst.reg & 7] = (in->src.mode == EA_IDX && lea_pc[in->src.reg]) ? word_table : 0;
            dself_rel[in->dst.reg & 7] = 0;
        }
        /* NGL: move.w (a0,d0.w),d1; add.l a0,d1; movea.l d1,a0; jmp (a0)  (KOF '98 $016DDE) */
        if (in->op == OP_ADD && in->src.mode == EA_AN && in->dst.mode == EA_DN && dword_tab[in->dst.reg & 7] &&
            lea_pc[in->src.reg & 7] == dword_tab[in->dst.reg & 7])
            dself_rel[in->dst.reg & 7] = dword_tab[in->dst.reg & 7];
        if (in->op == OP_MOVEA && in->size == 4 && in->src.mode == EA_DN && dself_rel[in->src.reg & 7])
            self_rel[in->dst.reg & 7] = dself_rel[in->src.reg & 7];
        if (in->op == OP_JMP || in->op == OP_JSR) {
            uint32_t base = 0;
            if (in->src.mode == EA_PCIDX) base = in->src.value;
            if (in->src.mode == EA_IDX && lea_pc[in->src.reg]) base = lea_pc[in->src.reg] + in->src.disp;
            if (base) {
                if (word_table) scan_word_table(word_table, base);
                scan_branch_table(base);
            }
            if (in->src.mode == EA_IDX && in->src.disp == 0 && in->src.xreg < 8 && !in->src.xlong &&
                lea_pc[in->src.reg & 7] && in->op == OP_JMP)
                note_threaded(lea_pc[in->src.reg & 7], a);
            if (in->src.mode == EA_IND && lea_back[in->src.reg & 7]) scan_unrolled_back(lea_back[in->src.reg & 7]);
            if (in->src.mode == EA_IND && self_rel[in->src.reg & 7]) scan_selfrel_table(self_rel[in->src.reg & 7]);
            if (in->src.mode == EA_IND && absw_tab[in->src.reg & 7]) scan_absword_table(absw_tab[in->src.reg & 7]);
            if (in->src.mode == EA_IND && lea_fwd[in->src.reg & 7]) scan_branch_table(lea_fwd[in->src.reg & 7]);
        }
        switch (in->op) {
        case OP_BRA:
            if (in->target <= a) mark_label(in->target);
            PUSH(in->target);
            break;
        case OP_BCC: case OP_DBCC:
            if (in->target <= a) mark_label(in->target);
            PUSH(in->target);
            PUSH(next);
            break;
        case OP_BSR: case OP_JSR: {
            int known = in->op == OP_BSR ? (t = in->target, 1) : static_target(&in->src, &t);
            if (known) add_seed(t);
            uint32_t r;
            int bc = 0;
            int sim = known && inline_continuation(t, next, &r, &bc);
            if (sim && bc) s_ret_const++;
            if (sim && r != next) {
                add_seed(r);                         /* continuation past the inline data */
                s_inline_calls++;
                /* NGL: code pointers in the inline data (Ragnagard: jsr $0BD4.w; dc.w $3200,$1FC4,$2000;
                 * "fixFOLR " - task registration with a 16-bit function address; REA/Rizin + breakpoint) */
                for (uint32_t q = next; q + 2 <= r && q + 2 - next <= 0x100; q += 2) {
                    uint32_t w = (uint32_t)(int32_t)(int16_t)rd16(q) & 0xFFFFFF, l = q + 4 <= r ? rd32(q) & 0xFFFFFF : 1;
                    uint32_t cand[2] = { w, l };
                    for (int c = 0; c < 2; c++) {
                        region_t *cr = find(cand[c]);
                        if (!cr || (cand[c] & 1) || cand[c] < 0x200 || (cr->flags[(cand[c] - cr->base) >> 1] & F_SEED)) continue;
                        if (!plausible_code(cand[c])) continue;
                        add_seed(cand[c]);
                        cr->flags[(cand[c] - cr->base) >> 1] |= F_WEAK;
                        s_inline_ptrs++;
                    }
                }
                break;                               /* do not read the data behind the call as code */
            }
            /* NGL: do not stop at calls that remove the return address - task switches (yield, Ragnagard
             * $0D6A) save it and resume there later; only plausible_code ends there */
            if (known && noreturn_call(t)) s_noreturn++;
            mark_label(next); PUSH(next);
            break;
        }
        case OP_JMP:
            if (static_target(&in->src, &t)) add_seed(t);
            break;
        case OP_RTS: case OP_RTE: case OP_RTR: case OP_ILLEGAL: case OP_LINEA: case OP_LINEF:
            break;
        case OP_TRAP: case OP_TRAPV: case OP_CHK: case OP_DIVU: case OP_DIVS:
        case OP_MOVE_TO_SR: case OP_ANDI_SR: case OP_ORI_SR: case OP_EORI_SR: case OP_STOP:
            mark_label(next); PUSH(next);
            break;
        default:
            PUSH(next);
            break;
        }
    }
#undef PUSH
    free(stack);
    qsort(list, nlist, sizeof(uint32_t), cmp_u32);
    if (s_nrt == s_caprt) { s_caprt = s_caprt ? s_caprt * 2 : 1024; s_rt = (routine_t *)realloc(s_rt, (size_t)s_caprt * sizeof(routine_t)); }
    s_rt[s_nrt].seed = seed;
    s_rt[s_nrt].addrs = list;
    s_rt[s_nrt].n = (int)nlist;
    s_nrt++;
}

int rc_in_routine(const rc_ctx_t *ctx, uint32_t a) {
    int lo = 0, hi = ctx->n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (ctx->addrs[mid] == a) return 1;
        if (ctx->addrs[mid] < a) lo = mid + 1; else hi = mid - 1;
    }
    return 0;
}

static int falls_through(op_t op) {
    switch (op) {
    case OP_BRA: case OP_JMP: case OP_JSR: case OP_BSR: case OP_RTS: case OP_RTE: case OP_RTR:
    case OP_ILLEGAL: case OP_LINEA: case OP_LINEF: case OP_TRAP: case OP_STOP:
    case OP_MOVE_TO_SR: case OP_ANDI_SR: case OP_ORI_SR: case OP_EORI_SR:
        return 0;
    default: return 1;
    }
}

static int32_t *owner_slot(uint32_t a) {
    region_t *r = find(a);
    return r ? &r->owner[(a - r->base) >> 1] : NULL;
}
static uint8_t flags_at(uint32_t a) {
    region_t *r = find(a);
    return r ? r->flags[(a - r->base) >> 1] : 0;
}

/* ---- output ---- */

static void emit_routine(FILE *o, int idx) {
    const routine_t *rt = &s_rt[idx];
    rc_ctx_t ctx = {rt->seed, rt->addrs, rt->n};
    fprintf(o, "\n/* routine $%06X: %d instructions */\nvoid %sr_%06X(void) {\n    switch (CPU.pc) {\n",
            rt->seed, rt->n, s_prefix, rt->seed);
    for (int i = 0; i < rt->n; i++) {
        int32_t *ow = owner_slot(rt->addrs[i]);
        if (ow && *ow == idx) fprintf(o, "    case 0x%06Xu: goto L_%06X;\n", rt->addrs[i], rt->addrs[i]);
    }
    fprintf(o, "    default: ng_bad_dispatch(CPU.pc); return;\n    }\n");
    for (int i = 0; i < rt->n; i++) {
        uint32_t a = rt->addrs[i];
        const insn_t *in = decode_at(a);
        char dis[128];
        m68k_disassemble(dis, a, M68K_CPU_TYPE_68000);
        for (char *p = dis; *p; p++) if (*p == '*' && p[1] == '/') *p = '+';
        fprintf(o, "L_%06X: /* %06X: %s */\n    ", a, a, dis);
        rc_emit_insn(o, &ctx, in);
        uint32_t next = a + (uint32_t)in->len;
        if (s_exact && (in->op == OP_MOVE_TO_SR || in->op == OP_ANDI_SR || in->op == OP_ORI_SR || in->op == OP_EORI_SR)) {
            /* mask changed: back to the dispatcher so that a pending interrupt is taken immediately */
            fprintf(o, "    CPU.pc = 0x%06Xu | ng_pc_hi; return;\n", next);
            continue;
        }
        if (s_exact && falls_through(in->op))
            fprintf(o, "    if (ng_cycles >= ng_next_event) { CPU.pc = 0x%06Xu | ng_pc_hi; return; }\n", next);
        if (falls_through(in->op) && (i + 1 >= rt->n || rt->addrs[i + 1] != next)) {
            if (rc_in_routine(&ctx, next)) fprintf(o, "    goto L_%06X;\n", next);
            else fprintf(o, "    CPU.pc = 0x%06Xu | ng_pc_hi; return;\n", next);
        }
    }
    fprintf(o, "}\n");
}

static FILE *open_out(const char *dir, const char *name) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    if (!f) fprintf(stderr, "error: cannot write %s\n", path);
    return f;
}

static const char k_banner[] =
    "/* Generated by m68krecomp from your own ROM dump. Derived from copyrighted\n"
    " * code: never commit or distribute this file. */\n";

static int write_output(const char *dir, int nfiles, const char *game) {
    char hname[96];
    snprintf(hname, sizeof(hname), "%srecomp_common.h", s_prefix);
    FILE *h = open_out(dir, hname);
    if (!h) return -1;
    fprintf(h, "%s#pragma once\n#include <neogeorecomp/bus.h>\n#include <neogeorecomp/cpu.h>\n"
               "void ng_bad_dispatch(uint32_t pc);\n"
               "#ifdef _MSC_VER\n#pragma warning(disable: 4102 4189 4244 4146 4018)\n#endif\n"
               "#if defined(__GNUC__)\n#pragma GCC diagnostic ignored \"-Wunused-label\"\n"
               "#pragma GCC diagnostic ignored \"-Wunused-variable\"\n#endif\n", k_banner);
    fclose(h);

    for (int f = 0; f < nfiles; f++) {
        char name[64];
        snprintf(name, sizeof(name), "%srecomp_%02d.c", s_prefix, f);
        FILE *o = open_out(dir, name);
        if (!o) return -1;
        fprintf(o, "%s/* %s, part %d of %d */\n#include \"%s\"\n", k_banner, game, f + 1, nfiles, hname);
        for (int i = f; i < s_nrt; i += nfiles) emit_routine(o, i);
        fclose(o);
    }

    char tname[96];
    snprintf(tname, sizeof(tname), "%srecomp_table.c", s_prefix);
    FILE *t = open_out(dir, tname);
    if (!t) return -1;
    fprintf(t, "%s#include <neogeorecomp/neogeo.h>\n\n", k_banner);
    for (int i = 0; i < s_nrt; i++) fprintf(t, "void %sr_%06X(void);\n", s_prefix, s_rt[i].seed);
    fprintf(t, "\nconst ng_func_entry_t %sng_recomp_table[] = {\n", s_prefix);
    size_t count = 0;
    for (int ri = 0; ri < s_nreg; ri++) {
        region_t *r = &s_reg[ri];
        for (uint32_t w = 0; w < r->size / 2; w++) {
            if (r->owner[w] < 0) continue;
            fprintf(t, "    {0x%06Xu, %sr_%06X},\n", r->base + w * 2, s_prefix, s_rt[r->owner[w]].seed);
            count++;
        }
    }
    fprintf(t, "};\nconst size_t %sng_recomp_count = %zu;\n", s_prefix, count);

    /* NGL: bytes covered by translated instructions as ranges [start, end). The runtime uses them to detect
     * writes into translated code (self-modifying/overwritten code). */
    fprintf(t, "\nconst uint32_t %sng_code_ranges[][2] = {\n", s_prefix);
    size_t nranges = 0;
    for (int ri = 0; ri < s_nreg; ri++) {
        region_t *r = &s_reg[ri];
        uint8_t *cov = (uint8_t *)calloc(r->size, 1);
        for (int i = 0; i < s_nrt; i++)
            for (int k = 0; k < s_rt[i].n; k++) {
                uint32_t a = s_rt[i].addrs[k];
                const insn_t *in = decode_at(a);
                if (!in || a < r->base || a >= r->base + r->size) continue;
                for (uint32_t b = a; b < a + (uint32_t)in->len && b < r->base + r->size; b++) cov[b - r->base] = 1;
            }
        for (uint32_t o = 0; o < r->size; ) {
            if (!cov[o]) { o++; continue; }
            uint32_t e = o;
            while (e < r->size && cov[e]) e++;
            fprintf(t, "    {0x%06Xu, 0x%06Xu},\n", r->base + o, r->base + e);
            nranges++;
            o = e;
        }
        free(cov);
    }
    if (!nranges) fprintf(t, "    {0u, 0u},\n");
    fprintf(t, "};\nconst size_t %sng_code_nranges = %zu;\n", s_prefix, nranges);
    if (s_ram) {
        /* NGL: bytes under the code ranges - the runtime only activates a RAM module if the RAM content there
         * matches exactly (code copied at runtime, several variants per address) */
        fprintf(t, "const uint8_t %sng_code_bytes[] = {", s_prefix);
        size_t nb = 0;
        for (int ri = 0; ri < s_nreg; ri++) {
            region_t *r = &s_reg[ri];
            uint8_t *cov = (uint8_t *)calloc(r->size, 1);
            for (int i = 0; i < s_nrt; i++)
                for (int k = 0; k < s_rt[i].n; k++) {
                    uint32_t a = s_rt[i].addrs[k];
                    const insn_t *in = decode_at(a);
                    if (!in || a < r->base || a >= r->base + r->size) continue;
                    for (uint32_t b = a; b < a + (uint32_t)in->len && b < r->base + r->size; b++) cov[b - r->base] = 1;
                }
            for (uint32_t o = 0; o < r->size; o++)
                if (cov[o]) { fprintf(t, "%s0x%02X", !nb ? "\n    " : nb % 16 ? "," : ",\n    ", r->data[o]); nb++; }
            free(cov);
        }
        fprintf(t, "%s};\n", nb ? "\n" : "0");
    }
    fclose(t);
    if (s_zero_runs) fprintf(stderr, "[m68krecomp] zero runs not translated: %ld\n", s_zero_runs);
    fprintf(stderr, "[m68krecomp] %d routines, %zu dispatch entries -> %s\n", s_nrt, count, dir);
    return 0;
}

static void add_region(const char *name, uint32_t base, uint32_t size, const uint8_t *data) {
    region_t *r = &s_reg[s_nreg++];
    r->name = name; r->base = base; r->size = size; r->data = data;
    r->flags = (uint8_t *)calloc(size / 2, 1);
    r->owner = (int32_t *)malloc(size / 2 * sizeof(int32_t));
    for (uint32_t i = 0; i < size / 2; i++) r->owner[i] = -1;
    r->cache = (insn_t **)calloc(size / 2, sizeof(insn_t *));
    r->visit = (uint32_t *)calloc(size / 2, sizeof(uint32_t));
}

static uint32_t rd32(uint32_t a) {
    int ok = 1;
    return ((uint32_t)img_read16(a, &ok) << 16) | img_read16(a + 2, &ok);
}

static int load_entries(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "error: cannot open %s\n", path); return -1; }
    char line[64];
    int n = 0;
    while (fgets(line, sizeof(line), f)) {
        char *end;
        unsigned long v = strtoul(line, &end, 16);
        if (end != line) { add_seed((uint32_t)v); n++; }
    }
    fclose(f);
    fprintf(stderr, "[m68krecomp] %d extra entry points from %s\n", n, path);
    return 0;
}

static int generate(const char *out, int nfiles, const char *name, int scan_pointers) {
    if (scan_pointers) {
        /* Code reached only through data (task tables, state pointers):
         * any aligned 32-bit value in the program that points at plausible
         * code becomes a seed. */
        size_t before = s_nwork;
        for (int ri = 0; ri < s_nreg; ri++)
            for (uint32_t off = 0; off + 4 <= s_reg[ri].size; off += 2)
                note_code_pointer(rd32(s_reg[ri].base + off));
        fprintf(stderr, "[m68krecomp] pointer scan: %zu seeds\n", s_nwork - before);
    }

    while (s_nwork) explore(s_work[--s_nwork]);
    if (!s_ram) {
        scan_threaded();                             /* NGL: handlers of threaded code */
        scan_slot_tables();                          /* NGL: jump tables with a base from the caller */
    }
    while (s_nwork) explore(s_work[--s_nwork]);
    if (s_absw_seeds) fprintf(stderr, "[m68krecomp] tables of absolute 16-bit addresses: %zu entries\n", s_absw_seeds);
    if (s_offtab_seeds) fprintf(stderr, "[m68krecomp] offset tables with base: %zu entries\n", s_offtab_seeds);
    if (s_slot_seeds) fprintf(stderr, "[m68krecomp] jump table slots (runs >= 4): %zu entries\n", s_slot_seeds);
    if (s_thr_seeds) fprintf(stderr, "[m68krecomp] Threaded Code: %d Basis(en), %zu Handler\n", s_nthr, s_thr_seeds);

    /* NGL: linear sweep. Code without a recognisable reference (doubly indirect calls, return addresses
     * computed at runtime, KOF '98) usually sits right behind known functions. Every uncovered location
     * immediately after rts/rte/jmp/bra (nop padding skipped) that decodes plausibly as code becomes an
     * entry. Safe: an entry decodes like the CPU at that address; misdetected junk only costs code size.
     * Repeated until nothing new is added. */
    /* NGL: until nothing new is added (previously 16 passes; chains of small handlers behind bra.w need one
     * pass per link - Samurai Shodown III $06A384..., verified with REA/Rizin) */
    for (int pass = 0; s_sweep && !s_ram && pass < 4096; pass++) {
        size_t added = 0;
        for (int ri = 0; ri < s_nreg; ri++) {
            region_t *r = &s_reg[ri];
            /* NGL: only instruction starts count, not covered bytes - an offset-decoded instruction from an
             * operand (KOF '99 $1A010 inside jsr $25B0.l) otherwise hid the real handler $1A014 behind the
             * rts; an overlapping strand decodes like the CPU at that address and is correct. */
            uint8_t *cov = (uint8_t *)calloc(r->size, 1);
            for (int i = 0; i < s_nrt; i++)
                for (int k = 0; k < s_rt[i].n; k++) {
                    uint32_t a = s_rt[i].addrs[k];
                    if (a >= r->base && a < r->base + r->size) cov[a - r->base] = 1;
                }
            for (int i = 0; i < s_nrt; i++)
                for (int k = 0; k < s_rt[i].n; k++) {
                    uint32_t a = s_rt[i].addrs[k];
                    const insn_t *in = decode_at(a);
                    if (!in || (in->op != OP_RTS && in->op != OP_RTE && in->op != OP_JMP && in->op != OP_BRA)) continue;
                    uint32_t c = a + (uint32_t)in->len;
                    for (int g = 0; g < 8; g++) {                 /* skip padding */
                        const insn_t *pad = decode_at(c);
                        if (!pad || pad->op != OP_NOP) break;
                        c += 2;
                    }
                    if (c < r->base || c >= r->base + r->size || cov[c - r->base]) continue;
                    if (r->flags[(c - r->base) >> 1] & F_SEED) continue;
                    if (plausible_code(c)) {
                        add_seed(c); added++;
                        r->flags[(c - r->base) >> 1] |= F_WEAK;
                    }
                }
            free(cov);
        }
        if (!added) break;
        if (pass < 8 || !(pass & 63)) fprintf(stderr, "[m68krecomp] linear sweep %d: %zu new entries\n", pass + 1, added);
        while (s_nwork) explore(s_work[--s_nwork]);
    }
    if (s_noreturn) fprintf(stderr, "[m68krecomp] %zu calls that remove their return address (path end for plausible_code)\n", s_noreturn);
    if (s_ret_const) fprintf(stderr, "[m68krecomp] %zu inline calls with a constant return shift\n", s_ret_const);
    if (s_inline_ptrs) fprintf(stderr, "[m68krecomp] %zu code pointers in inline data\n", s_inline_ptrs);
    if (s_inline_calls) fprintf(stderr, "[m68krecomp] %zu calls with inline parameters (return simulated)\n", s_inline_calls);
    if (s_selfrel) fprintf(stderr, "[m68krecomp] %zu targets from self-relative offset tables\n", s_selfrel);
    if (s_unrolled_back) fprintf(stderr, "[m68krecomp] %zu backward jumps into unrolled sequences\n", s_unrolled_back);

    /* NGL: entries in the middle of an instruction of a strong routine (pointer scan hit an operand, Fatal
     * Fury 2: $2112 inside the operand of jsr $54C8.l at $210E; verified with REA/Rizin) are weak. Otherwise
     * the misdecode owns real code ($2120, $2130) together with adjacent data ($5178), and a write to the
     * data drags the real code into the interpreter. */
    for (int ri = 0; ri < s_nreg; ri++) {
        region_t *r = &s_reg[ri];
        uint8_t *inner = (uint8_t *)calloc(r->size / 2 + 1, 1);
        for (int i = 0; i < s_nrt; i++) {
            if (flags_at(s_rt[i].seed) & (F_WEAK | F_DATA)) continue;
            for (int k = 0; k < s_rt[i].n; k++) {
                uint32_t a = s_rt[i].addrs[k];
                const insn_t *in = decode_at(a);
                if (!in || a < r->base || a >= r->base + r->size) continue;
                for (uint32_t b = a + 2; b < a + (uint32_t)in->len && b < r->base + r->size; b += 2) {
                    inner[(b - r->base) >> 1] = 1;
                    static long od2 = -2;
                    if (od2 == -2) { const char *e = getenv("NGL_OWNER_DEBUG"); od2 = e ? strtol(e, NULL, 16) : -1; }
                    if ((long)b == od2 || (long)b + 6 == od2 || (long)b + 10 == od2)
                        fprintf(stderr, "[owner] %06X lies inside instruction %06X (length %d) of routine %06X (flags %x)\n",
                                (unsigned)b, a, in->len, s_rt[i].seed, flags_at(s_rt[i].seed));
                }
            }
        }
        for (int i = 0; i < s_nrt; i++) {
            uint32_t sd = s_rt[i].seed;
            if (sd < r->base || sd >= r->base + r->size || !inner[(sd - r->base) >> 1]) continue;
            if (!(r->flags[(sd - r->base) >> 1] & F_WEAK)) { r->flags[(sd - r->base) >> 1] |= F_WEAK; s_interior++; }
        }
        free(inner);
    }
    if (s_interior) fprintf(stderr, "[m68krecomp] %zu entries in the middle of instructions (weak)\n", s_interior);

    /* Seeds own themselves; other entry points go to the first routine
     * that contains them. */
    for (int i = 0; i < s_nrt; i++) {
        int32_t *ow = owner_slot(s_rt[i].seed);
        if (ow && s_rt[i].n > 0) *ow = i;
    }
    for (int i = 0; i < s_nrt; i++)
        for (int k = 0; k < s_rt[i].n; k++) {
            uint32_t a = s_rt[i].addrs[k];
            int32_t *ow = owner_slot(a);
            if (!ow) continue;
            if (*ow < 0) { if (s_exact || (flags_at(a) & (F_SEED | F_LABEL))) *ow = i; continue; }
            /* NGL: in exact mode a weak routine - entry only from the linear sweep (F_WEAK) or target of
             * absolute data accesses (F_DATA, i.e. more likely a variable that the pointer scan took for a
             * code pointer) - loses ownership to a routine from a real reference. Otherwise e.g. the variable
             * $07212C in front of a function (Cyber-Lip, `btst d0,$7212C.l`) owns its body, and a write to
             * the variable drags the whole function into the interpreter. (A pure proximity rule made KOF '98
             * worse: data word with a real pointer.) */
            uint32_t cur = s_rt[*ow].seed, mine = s_rt[i].seed;
            {   /* diagnostics: NGL_OWNER_DEBUG=addr reports the ownership decision including flags */
                static long od = -2;
                if (od == -2) { const char *e = getenv("NGL_OWNER_DEBUG"); od = e ? strtol(e, NULL, 16) : -1; }
                if ((long)a == od) fprintf(stderr, "[owner] %06X: owner %06X (flags %x), candidate %06X (flags %x)\n",
                                           a, cur, flags_at(cur), mine, flags_at(mine));
            }
            if (s_exact && cur != a && (flags_at(cur) & (F_WEAK | F_DATA)) && !(flags_at(mine) & (F_WEAK | F_DATA))) *ow = i;
        }

    if (s_exact) {
        /* NGL: partition - every instruction only in the routine that owns it. Without this, shared code was
         * copied into every routine that reaches it (Power Spikes II: 28 times, 700 MB of C). In exact mode
         * every instruction address is a re-entry point; jumps into foreign code go through the dispatcher
         * (same semantics, no timing effect). */
        size_t before = 0, after = 0;
        for (int i = 0; i < s_nrt; i++) {
            int k = 0;
            before += (size_t)s_rt[i].n;
            for (int j = 0; j < s_rt[i].n; j++) {
                int32_t *ow = owner_slot(s_rt[i].addrs[j]);
                if (ow && *ow == i) s_rt[i].addrs[k++] = s_rt[i].addrs[j];
            }
            s_rt[i].n = k;
            after += (size_t)k;
        }
        fprintf(stderr, "[m68krecomp] partition: %zu -> %zu emitted instructions\n", before, after);

        /* NGL: split oversized routines into functions of at most ROUTINE_MAX instructions. gcc's time grows
         * much faster than linearly with the size of one function (labels, switch): Strikers 1945 Plus has a
         * data table in bank 1 ($28FC98, words $54xx $6120, checked with REA/Rizin) reached through pointers
         * from the P-ROM meant for another bank; it decodes as 108757 instructions and gcc did not finish in
         * 30 minutes. Same semantics: in exact mode every instruction is a dispatch entry, and a branch or a
         * fall-through into another part leaves through the dispatcher (as for code owned by another
         * routine). The addresses are sorted, so each part is a contiguous slice. */
        int nsplit = 0, nbig = s_nrt;
        for (int i = 0; i < nbig; i++) {
            if (s_rt[i].n <= ROUTINE_MAX) continue;
            nsplit++;
            for (int k = ROUTINE_MAX; k < s_rt[i].n; k += ROUTINE_MAX) {
                if (s_nrt == s_caprt) { s_caprt *= 2; s_rt = (routine_t *)realloc(s_rt, (size_t)s_caprt * sizeof(routine_t)); }
                routine_t part = { s_rt[i].addrs[k], s_rt[i].addrs + k,
                                   s_rt[i].n - k < ROUTINE_MAX ? s_rt[i].n - k : ROUTINE_MAX };
                for (int j = 0; j < part.n; j++) { int32_t *ow = owner_slot(part.addrs[j]); if (ow) *ow = s_nrt; }
                s_rt[s_nrt++] = part;
            }
            s_rt[i].n = ROUTINE_MAX;
        }
        if (nsplit) fprintf(stderr, "[m68krecomp] %d routine(s) over %d instructions split\n", nsplit, ROUTINE_MAX);
    }

    size_t insns = 0;
    for (int i = 0; i < s_nrt; i++) insns += (size_t)s_rt[i].n;
    fprintf(stderr, "[m68krecomp] %s: %zu instructions emitted across routines\n", name, insns);
    return write_output(out, nfiles, name) ? 1 : 0;
}

int ng_recomp_main(int argc, char **argv, const ng_game_t *game) {
    const char *rom_path = "roms", *bios_path = NULL, *bios_name = "sp-s2.sp1", *out = "generated";
    const char *entries[16];
    int nentries = 0, nfiles = 16, scan_pointers = 1;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *next = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--rom-path") && next) { rom_path = next; i++; }
        else if (!strcmp(a, "--bios-path") && next) { bios_path = next; i++; }
        else if (!strcmp(a, "--bios") && next) { bios_name = next; i++; }
        else if (!strcmp(a, "--out") && next) { out = next; i++; }
        else if (!strcmp(a, "--files") && next) { nfiles = atoi(next); i++; }
        else if (!strcmp(a, "--no-pointer-scan")) scan_pointers = 0;
        else if (!strcmp(a, "--entries") && next && nentries < 16) { entries[nentries++] = next; i++; }
        else {
            fprintf(stderr, "usage: %s [--rom-path DIR] [--bios-path DIR] [--bios FILE] [--out DIR]\n"
                            "          [--files N] [--entries FILE]...\n", argv[0]);
            return 2;
        }
    }
    if (!bios_path) bios_path = rom_path;
    if (nfiles < 1) nfiles = 1;

    uint8_t *prom = ng_load_prom(rom_path, game);
    size_t bios_size;
    uint8_t *bios = ng_read_file(bios_path, bios_name, &bios_size);
    if (!prom || !bios || bios_size < 0x20000) { fprintf(stderr, "error: missing ROM files\n"); return 1; }
    ng_swap16(bios, 0x20000);

    uint32_t fixed = game->prom_size < 0x100000 ? game->prom_size : 0x100000;
    add_region("prom", 0x000000, fixed, prom);
    if (game->prom_size > 0x100000) {
        uint32_t banked = game->prom_size - 0x100000;
        add_region("bank", 0x200000, banked > 0x100000 ? 0x100000 : banked, prom + 0x100000);
    }
    add_region("bios", 0xC00000, 0x20000, bios);

    m68k_init();
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);

    /* Vectors 1-63 of both tables (vector 0 is the stack pointer). */
    for (int v = 1; v < 64; v++) { add_seed(rd32(0xC00000 + v * 4)); add_seed(rd32(v * 4)); }
    /* Cartridge header entry points the BIOS calls: USER, PLAYER_START,
     * DEMO_END, COIN_SOUND. */
    add_seed(0x122); add_seed(0x128); add_seed(0x12E); add_seed(0x134);
    for (int i = 0; i < nentries; i++) if (load_entries(entries[i])) return 1;
    return generate(out, nfiles, game->name, scan_pointers);
}

/* ---- raw images ----
 * m68krecomp --raw FILE --base ADDR [--entry ADDR]... --prefix P --out DIR
 * Recompiles a flat big-endian 68000 image (the conformance corpus uses
 * this); seeds are the given entries plus the usual pointer scan. */
int rc_raw_main(int argc, char **argv) {
    const char *raw = NULL, *out = "generated", *entries_file = NULL, *xrefs[64];
    uint32_t base = 0, ents[32];
    int nents = 0, nfiles = 1, nxrefs = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *next = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--raw") && next) { raw = next; i++; }
        else if (!strcmp(a, "--base") && next) { base = (uint32_t)strtoul(next, NULL, 0); i++; }
        else if (!strcmp(a, "--entry") && next && nents < 32) { ents[nents++] = (uint32_t)strtoul(next, NULL, 0); i++; }
        else if (!strcmp(a, "--prefix") && next) { s_prefix = next; i++; }
        else if (!strcmp(a, "--out") && next) { out = next; i++; }
        else if (!strcmp(a, "--files") && next) { nfiles = atoi(next); i++; }
        else if (!strcmp(a, "--entries") && next) { entries_file = next; i++; }   /* NGL: entry list */
        else if (!strcmp(a, "--exact")) { s_exact = 1; rc_exact = 1; }              /* NGL: exact time slices */
        else if (!strcmp(a, "--sweep")) s_sweep = 1;                                 /* NGL: linear sweep */
        else if (!strcmp(a, "--xref") && next && nxrefs < 64) { xrefs[nxrefs++] = next; i++; }   /* NGL: pointers from other modules */
        else if (!strcmp(a, "--ram")) { s_ram = 1; s_sweep = 0; }                   /* NGL: RAM snapshot */
        else {
            fprintf(stderr, "usage: m68krecomp --raw FILE --base ADDR [--entry ADDR]... [--prefix P] [--out DIR] [--files N]\n");
            return 2;
        }
    }
    if (!raw || (!nents && !entries_file)) { fprintf(stderr, "error: --raw and at least one --entry are required\n"); return 2; }
    FILE *f = fopen(raw, "rb");
    if (!f) { fprintf(stderr, "error: cannot open %s\n", raw); return 1; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint32_t size = ((uint32_t)n + 0xFFFF) & ~0xFFFFu;   /* whole pages: reads past the end see zero */
    uint8_t *img = (uint8_t *)calloc(1, size);
    if (fread(img, 1, (size_t)n, f) != (size_t)n) { fclose(f); return 1; }
    fclose(f);
    add_region("raw", base, size, img);
    m68k_init();
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);
    for (int i = 0; i < nents; i++) add_seed(ents[i]);
    if (entries_file && load_entries(entries_file)) return 1;
    /* NGL: pointers from other program files (Top Hunter: constructors in G046_0.PRG, pointers only in
     * G046_1.PRG; verified with a runtime watch). The files are only searched, not translated; hits go
     * through plausible_code and are weak entries. */
    size_t xseeds = 0;
    for (int k = 0; k < nxrefs && !s_ram; k++) {
        FILE *xf = fopen(xrefs[k], "rb");
        if (!xf) continue;
        uint8_t buf[4]; long pos = 0;
        fseek(xf, 0, SEEK_END); long xn = ftell(xf); fseek(xf, 0, SEEK_SET);
        uint8_t *xd = (uint8_t *)malloc((size_t)xn + 4);
        if (xd && fread(xd, 1, (size_t)xn, xf) == (size_t)xn)
            for (pos = 0; pos + 4 <= xn; pos += 2) {
                memcpy(buf, xd + pos, 4);
                uint32_t t = ((uint32_t)buf[0] << 24 | (uint32_t)buf[1] << 16 | (uint32_t)buf[2] << 8 | buf[3]) & 0xFFFFFF;
                region_t *r = find(t);
                if (!r || (t & 1) || (r->flags[(t - r->base) >> 1] & F_SEED)) continue;
                if (t < 0x200 && r->base == 0) continue;
                if (!plausible_code(t)) continue;
                add_seed(t);
                r->flags[(t - r->base) >> 1] |= F_WEAK;
                xseeds++;
            }
        free(xd); fclose(xf);
    }
    if (xseeds) fprintf(stderr, "[m68krecomp] pointers from other modules: %zu entries\n", xseeds);
    if (nfiles < 1) nfiles = 1;
    return generate(out, nfiles, raw, !s_ram);
}
