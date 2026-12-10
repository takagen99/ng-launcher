/* Runtime for statically recompiled 68k code. The register set ng_cpu (neogeorecomp/cpu.h) is the
 * authoritative CPU state. The dispatcher calls the translated C routine for the current PC. Only when there
 * is no translation for an address, or for BIOS HLE, is the state handed to Musashi (fallback/reference).
 * Translated programs come as "modules" from a library built per game (dlopen). A module becomes active as
 * soon as the HLE loads exactly this file (name, load address, content hash) into memory - this is how NGCD
 * overlays work too. */
#include "ngcd.h"
#include "recomp_rt.h"
#include "savestate.h"
#include "m68k.h"
#include <neogeorecomp/bus.h>
#include <neogeorecomp/neogeo.h>
#include "platform.h"
#include "rt/ngl_host.h"
#include <sys/stat.h>
int  ngl_mus_stopped(void);
void ngl_mus_set_stopped(int s);
void hle_break_check(unsigned int pc);
#include <string.h>
#include <stdlib.h>

uint8_t *ngl_ram;
uint8_t ngl_code_page[32];

static ng_func_t *fnmap;              /* per word address in the 2 MiB RAM */
/* Cartridge (SYS_AES): P-ROM banks in the window $200000-$2FFFFF. Every bank base seen at runtime is reported
 * once like a loaded program file ("BANKn" when MiB-aligned, otherwise "BANKX<base>", SMA/PVC) and gets its
 * own entry table; a bank switch only sets cur_tab. */
int ngl_cart;
typedef struct { uint32_t base; ng_func_t *tab; } BankTab;
static BankTab banks[256]; static int nbanks;
static ng_func_t *cur_tab;
static uint32_t cur_base = 0xFFFFFFFF;
static bool rt_ready;
static ng_func_t *reg_tab;                      /* table of the bank reported last */
static const ngl_module_t *modules;
static int nmodules;
static bool enabled;
static bool in_musashi;
static int reset_deficit;             /* reset cycles missing from line 0 (like Musashi) */

/* statistics */
static uint64_t st_native_calls, st_fallback_slices, st_fallback_cycles, st_native_cycles;
static uint32_t miss_pc[4096]; static int nmiss;
static uint64_t st_trampolines;       /* RAM jump vectors followed directly (jmp abs.l) */
static FILE *profile;
static char export_dir[512];

void recomp_set_export_dir(const char *d) { snprintf(export_dir, sizeof export_dir, "%s", d); }

/* ---------- learning translation ---------------------------------------------
 * In learning mode (game library from the cache or --learn DIR), addresses that had to run in the interpreter
 * and program files without a translation are appended to DIR/learned.txt (same format as --profile:
 * MISS/LOAD), the files themselves go to DIR/prg. Entries already known are not written again, so that an
 * address that must stay in the interpreter permanently (e.g. overwritten code) does not trigger endless re-
 * translation. tools/recomp_ngcd.py --learn includes them next time. */
static char learn_dir[512];
static FILE *learn_f;
static uint8_t learned_bits[0x1000000 / 16];   /* one bit per even 24-bit address */
static int learn_new;

static FILE *learn_file(void)
{
    if (!learn_f && learn_dir[0]) {
        char p[600];
        snprintf(p, sizeof p, "%s/learned.txt", learn_dir);
        learn_f = fopen(p, "a");
        if (!learn_f) learn_dir[0] = 0;
    }
    return learn_f;
}

void recomp_enable_learning(const char *dir)
{
    snprintf(learn_dir, sizeof learn_dir, "%s", dir);
    char p[600], line[128];
    snprintf(p, sizeof p, "%s/learned.txt", dir);
    FILE *f = fopen(p, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        unsigned a;
        if (sscanf(line, "MISS %x", &a) == 1 && a < 0x1000000) learned_bits[a >> 4] |= (uint8_t)(1u << ((a >> 1) & 7));
    }
    fclose(f);
}

int recomp_learned_new(void) { return learn_new; }

static void learn_miss(uint32_t pc, uint32_t from)
{
    if (!learn_dir[0] || (pc & 1) || pc >= (ngl_cart ? 0x300000u : 0x200000u)) return;   /* RAM/P-ROM (BIOS HLE stays out) */
    uint8_t bit = (uint8_t)(1u << ((pc >> 1) & 7));
    if (learned_bits[pc >> 4] & bit) return;
    learned_bits[pc >> 4] |= bit;
    FILE *f = learn_file();
    if (!f) return;
    fprintf(f, "MISS %06x %06x\n", pc, from);
    fflush(f);
    learn_new++;
}

static void learn_load(const char *name, uint32_t offset, const uint8_t *data, size_t size, uint32_t h)
{
    if (!learn_dir[0]) return;
    char p[700];
    snprintf(p, sizeof p, "%s/prg/%s@%06x_%08x.bin", learn_dir, name, offset, h);
    FILE *f = fopen(p, "rb");
    if (f) { fclose(f); return; }                     /* already known */
    snprintf(p, sizeof p, "%s/prg", learn_dir);
    plat_mkdir(p);
    snprintf(p, sizeof p, "%s/prg/%s@%06x_%08x.bin", learn_dir, name, offset, h);
    if (!(f = fopen(p, "wb"))) return;
    fwrite(data, 1, size, f); fclose(f);
    if (!(f = learn_file())) return;
    fprintf(f, "LOAD %s %06x %06zx %08x\n", name, offset, size, h);
    fflush(f);
    learn_new++;
}

/* ---------- writes into translated code ------------------------------
 * The generator provides, per module, the bytes covered by translated instructions (mX_ng_code_ranges).
 * codebits marks them in RAM (2 MB), ngl_code_page the affected 64 KB pages (fast rejection in the write
 * path). When a code byte is overwritten, the routine owning that instruction loses all its entries: that
 * code then runs in the interpreter. If the routine is currently running, it returns to the dispatcher after
 * the current instruction (ng_next_event). */
static uint8_t codebits[0x200000 / 8];
static const uint32_t (*mod_ranges[256])[2]; static size_t mod_nranges[256];
static const uint8_t *mod_bytes[256];           /* RAM modules: expected bytes under the code ranges */
static uint64_t st_code_writes, st_invalidated;
static inline bool code_bit(uint32_t a) { return codebits[a >> 3] >> (a & 7) & 1; }
static inline void set_code_bit(uint32_t a, bool v)
{
    if (v) codebits[a >> 3] |= (uint8_t)(1u << (a & 7)); else codebits[a >> 3] &= (uint8_t)~(1u << (a & 7));
}
static void code_pages_update(void)
{
    for (int pg = 0; pg < 32; pg++) {
        uint8_t any = 0;
        for (uint32_t i = (uint32_t)pg << 13; i < ((uint32_t)pg + 1) << 13 && !any; i++) any = codebits[i];
        ngl_code_page[pg] = any != 0;
    }
}

/* ---------- save states: activation log ---------------------------------------
 * The dispatch tables point into the game library, so they are not saved. Instead every program file load
 * (name, address, size, hash) and every invalidation by a write into code is logged in order; loading a
 * state clears the tables and replays the log. Events that a later load covers completely are dropped, so
 * the log stays small. Logged in interpreter mode too, so a state also works after the game is translated. */
typedef struct { uint8_t kind; char name[23]; uint32_t addr, size, hash; } ActEvent;   /* kind 0 load, 1 write */
#define ACT_MAX 2048
static ActEvent act_log[ACT_MAX];
static int nact;
static bool replaying;

static void act_add(int kind, const char *name, uint32_t addr, uint32_t size, uint32_t hash)
{
    if (replaying) return;
    if (kind == 0) {
        int w = 0;
        for (int i = 0; i < nact; i++) {
            const ActEvent *e = &act_log[i];
            bool covered = e->addr >= addr && (e->kind == 0 ? e->addr + e->size <= addr + size : e->addr < addr + size);
            if (!covered) act_log[w++] = *e;
        }
        nact = w;
    }
    if (nact == ACT_MAX) { memmove(act_log, act_log + 1, sizeof *act_log * (ACT_MAX - 1)); nact--; }
    ActEvent *e = &act_log[nact++];
    memset(e, 0, sizeof *e);
    e->kind = (uint8_t)kind;
    snprintf(e->name, sizeof e->name, "%s", name);
    e->addr = addr; e->size = size; e->hash = hash;
}

void ngl_code_write(uint32_t a)
{
    a &= 0x1FFFFF;
    if (!fnmap || !code_bit(a)) return;
    st_code_writes++;
    /* instruction start: in exact mode every translated instruction has an entry */
    uint32_t s = a & ~1u; ng_func_t fn = NULL;
    for (int k = 0; k < 6; k++) { if ((fn = fnmap[s >> 1]) || !s) break; s -= 2; }
    if (!fn) return;
    act_add(1, "", a, 0, 0);
    for (uint32_t i = 0; i < 0x100000; i++) {
        if (fnmap[i] != fn) continue;
        fnmap[i] = NULL;
        for (uint32_t b = i << 1; b < (i << 1) + 10 && b < 0x200000; b++) {   /* bytes of this instruction */
            if (b > (i << 1) && !(b & 1) && fnmap[b >> 1]) break;
            if (!code_bit(b)) break;
            set_code_bit(b, false);
        }
    }
    if (st_invalidated++ < 10)
        port_log("recomp: write into translated code at %06x (frame %llu) - routine handed to the interpreter\n",
                 a, (unsigned long long)ng->frame);
    ng_next_event = 0;                         /* leave the running routine after the instruction */
}

/* ---------- verify mode ------------------------------------------------------
 * Every native block runs with logged writes (old values are remembered). Then the RAM is restored and
 * Musashi executes the same number of instructions from the same state. Registers, flags, write sequence and
 * cycles are compared. Blocks with I/O accesses are skipped (side effects cannot be repeated). */
int ngl_verify;
static bool verify_enabled;
typedef struct { uint32_t a; int size; uint32_t v, old; } WLog;
static WLog wlog[2][4096]; static int nwlog[2]; static int wl_side;
static bool io_touched;
static uint64_t vf_blocks, vf_skipped, vf_mismatch, vf_cycdiff;
static uint32_t cd_pc[64]; static uint64_t cd_n[64]; static int cd_d[64];
static uint64_t vf_iocycdiff; static uint32_t io_pc[64]; static uint64_t io_n[64]; static int io_d[64], io_len[64];

void ngl_verify_io(void) { io_touched = true; }
void ngl_verify_write(uint32_t a, int size, uint32_t v)
{
    a &= 0xFFFFFF;
    if (a >= 0x200000) { io_touched = true; return; }
    if (nwlog[wl_side] < 4096) {
        uint32_t old = size == 1 ? ngl_ram[a] : (uint32_t)(ngl_ram[a] << 8 | ngl_ram[a + 1]);
        wlog[wl_side][nwlog[wl_side]++] = (WLog){ a, size, v, old };
    }
}
void recomp_enable_verify(void) { verify_enabled = true; }

static uint64_t st_bad_dispatch;
static uint32_t last_native;
static int bad_dispatch_flag;
/* set by every SR write of translated code (move/andi/ori/eori to SR, RTE, STOP): the 68000 (and Musashi,
   m68ki_set_sr) takes a pending interrupt the mask now allows before the next instruction, also when the
   write ends the time slice (Captain Tomaday $5F72: move.w (a7)+,sr with the budget used up) */
#define sr_written ng_sr_written            /* set in ng_set_sr (cpu.c): the library calls it directly */
void ng_bad_dispatch(uint32_t pc)
{
    bad_dispatch_flag = 1;   /* limited logging: an error in a loop must not flood the log */
    if (st_bad_dispatch++ < 20) port_log("recomp: invalid dispatch to %06x\n", pc);
}

uint32_t recomp_hash(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

/* Windows game libraries get the launcher's addresses through ngl_bind and name their tables through
   ngl_lookup (rt/ngl_host.h); Linux libraries resolve both directions through the dynamic linker */
static ngl_lookup_fn lib_lookup;
static void *lib_sym(void *lib, const char *name)
{
    void *p = plat_dlsym(lib, name);
    return p ? p : lib_lookup ? (void *)lib_lookup(name) : NULL;
}

static char load_error[256];
const char *recomp_load_error(void) { return load_error; }

bool recomp_load_library(const char *path)
{
    void *lib = plat_dlopen(path);
    if (!lib) {
        snprintf(load_error, sizeof load_error, "cannot load the game library (%s)", plat_dlerror());
        port_log("recomp: %s\n", load_error);
        return false;
    }
    lib_lookup = (ngl_lookup_fn)plat_dlsym(lib, "ngl_lookup");
    ngl_bind_fn bind = (ngl_bind_fn)plat_dlsym(lib, "ngl_bind");
    if (bind) {
        static ngl_host_t host;
        host = (ngl_host_t){ NGL_HOST_VERSION, &ng_cpu, &ng_cycles, &ng_next_event, &ng_icount, &ng_pc_hi,
                             &ngl_ram, ngl_code_page, &ngl_verify, &ngl_cart, bus_read8, bus_read16, bus_write8,
                             bus_write16, ngl_code_write, ngl_verify_write, ngl_verify_io, ng_set_sr, ng_exception,
                             ng_bad_dispatch };
        if (bind(&host)) {
            snprintf(load_error, sizeof load_error, "game library built for another launcher version");
            port_log("recomp: %s was built for another launcher version\n", path);
            return false;
        }
    }
    const ngl_module_t *m = lib_sym(lib, "ngl_modules");
    const int *n = lib_sym(lib, "ngl_nmodules");
    if (!m || !n) {
        snprintf(load_error, sizeof load_error, "game library contains no modules");
        port_log("recomp: %s contains no modules\n", path);
        return false;
    }
    modules = m; nmodules = *n;
    fnmap = calloc(0x100000, sizeof *fnmap);
    int with_ranges = 0;
    for (int i = 0; i < nmodules && i < 256; i++) {
        char sym[64];
        snprintf(sym, sizeof sym, "m%d_ng_code_ranges", i); mod_ranges[i] = lib_sym(lib, sym);
        snprintf(sym, sizeof sym, "m%d_ng_code_bytes", i); mod_bytes[i] = lib_sym(lib, sym);
        snprintf(sym, sizeof sym, "m%d_ng_code_nranges", i);
        const size_t *nr = lib_sym(lib, sym);
        mod_nranges[i] = nr ? *nr : 0;
        if (mod_ranges[i] && nr) with_ranges++;
    }
    if (with_ranges < nmodules)
        port_log("recomp: %d of %d modules without code ranges (old library) - writes into code are not detected there\n",
                 nmodules - with_ranges, nmodules);
    enabled = true;
    port_log("recomp: %d module(s) from %s\n", nmodules, path);
    return true;
}

bool recomp_active(void) { return enabled; }

void recomp_open_profile(const char *path)
{
    profile = fopen(path, "w");
}

static bool activate_file(const char *name, uint32_t offset, uint32_t size, uint32_t h);

/* Called by the HLE after every program file load. */
void recomp_on_load(const char *name, uint32_t offset, const uint8_t *data, size_t size)
{
    if (profile) {
        fprintf(profile, "LOAD %s %06x %06zx %08x\n", name, offset, size, recomp_hash(data, size));
        fflush(profile);
    }
    if (export_dir[0]) {   /* save the program file for the generator (stays local) */
        char p[700];
        snprintf(p, sizeof p, "%s/%s@%06x_%08x.bin", export_dir, name, offset, recomp_hash(data, size));
        FILE *f = fopen(p, "wb");
        if (f) { fwrite(data, 1, size, f); fclose(f); }
    }
    bool bank = ngl_cart && offset == 0x200000 && !strncmp(name, "BANK", 4);
    if (!bank) act_add(0, name, offset, (uint32_t)size, recomp_hash(data, size));
    if (!enabled) return;
    if (bank) {   /* P-ROM bank: own table */
        if (!reg_tab) return;
        ng_func_t **fnb = &reg_tab;
        uint32_t h = recomp_hash(data, size);
        for (int i = 0; i < nmodules; i++) {
            const ngl_module_t *m = &modules[i];
            if (m->base != offset || m->size != size || m->hash != h || strcasecmp(m->file, name)) continue;
            for (size_t k = 0; k < *m->count; k++)
                if (m->table[k].addr >= 0x200000 && m->table[k].addr < 0x300000)
                    (*fnb)[(m->table[k].addr - 0x200000) >> 1] = m->table[k].fn;
            if (ng->trace) port_log("recomp: %s active (%zu entries)\n", name, *m->count);
            return;
        }
        learn_load(name, offset, data, size, h);
        return;
    }
    uint32_t h = recomp_hash(data, size);
    if (activate_file(name, offset, (uint32_t)size, h)) return;
    learn_load(name, offset, data, size, h);
    if (ng->trace) port_log("recomp: no translation for %s @%06x (hash %08x) - interpreter\n", name, offset, h);
}

/* a program file is now at offset: clear the range and activate the matching module, if any */
static bool activate_file(const char *name, uint32_t offset, uint32_t size, uint32_t h)
{
    for (uint32_t a = offset & ~1u; a < offset + size && a < 0x200000; a += 2) fnmap[a >> 1] = NULL;
    for (uint32_t a = offset; a < offset + size && a < 0x200000; a++) set_code_bit(a, false);
    for (int i = 0; i < nmodules; i++) {
        const ngl_module_t *m = &modules[i];
        if (m->base != offset || m->size != size || m->hash != h || strcasecmp(m->file, name)) continue;
        for (size_t k = 0; k < *m->count; k++)
            if (m->table[k].addr < 0x200000) fnmap[m->table[k].addr >> 1] = m->table[k].fn;
        if (i < 256 && mod_ranges[i] && !(ngl_cart && offset < 0x100000))   /* P-ROM is not writable */
            for (size_t k = 0; k < mod_nranges[i]; k++)
                for (uint32_t b = mod_ranges[i][k][0]; b < mod_ranges[i][k][1] && b < 0x200000; b++) set_code_bit(b, true);
        code_pages_update();
        if (ng->trace) port_log("recomp: module %s @%06x active (%zu entries)\n", name, offset, *m->count);
        return true;
    }
    code_pages_update();
    return false;
}

static inline ng_func_t lookup(uint32_t pc)
{
    pc &= 0xFFFFFF;
    if (pc & 1) return NULL;
    if (pc < 0x200000) return fnmap[pc >> 1];
    if (ngl_cart && pc < 0x300000) return cur_tab ? cur_tab[(pc - 0x200000) >> 1] : NULL;
    return NULL;
}

/* ---------- state exchange with Musashi --------------------------------- */
static void to_musashi(void)
{
    for (int i = 0; i < 8; i++) {
        m68k_set_reg(M68K_REG_D0 + i, CPU.d[i]);
        if (i < 7) m68k_set_reg(M68K_REG_A0 + i, CPU.a[i]);
    }
    uint32_t ssp = CPU.s ? CPU.a[7] : CPU.osp, usp = CPU.s ? CPU.osp : CPU.a[7];
    m68k_set_reg(M68K_REG_SR, ng_get_sr());
    m68k_set_reg(M68K_REG_ISP, ssp);
    m68k_set_reg(M68K_REG_USP, usp);
    m68k_set_reg(M68K_REG_A7, CPU.a[7]);
    m68k_set_reg(M68K_REG_PC, (CPU.pc & 0xFFFFFF) | ng_pc_hi);   /* Musashi: full 32-bit PC */
    ngl_mus_set_stopped(CPU.stopped);
}

static void from_musashi(void)
{
    for (int i = 0; i < 8; i++) {
        CPU.d[i] = m68k_get_reg(NULL, M68K_REG_D0 + i);
        CPU.a[i] = m68k_get_reg(NULL, M68K_REG_A0 + i);
    }
    uint16_t sr = (uint16_t)m68k_get_reg(NULL, M68K_REG_SR);
    CPU.t = (sr >> 15) & 1; CPU.s = (sr >> 13) & 1; CPU.ipl = (sr >> 8) & 7;
    ng_set_ccr(sr);
    CPU.osp = CPU.s ? m68k_get_reg(NULL, M68K_REG_USP) : m68k_get_reg(NULL, M68K_REG_ISP);
    CPU.pc = m68k_get_reg(NULL, M68K_REG_PC);
    CPU.stopped = (uint8_t)ngl_mus_stopped();
}

void recomp_sync_from_musashi(void) { from_musashi(); }
void recomp_sync_to_musashi(void) { to_musashi(); }

/* ---------- Dispatcher ---------------------------------------------------- */
int ngl_irq_wait_cycles(int pos);
static int irq_level(void)
{
    for (int i = 3; i >= 1; i--) if (ng->irq_pending & (1 << i)) return i;
    return 0;
}

static int64_t line_target;              /* end of the current line; continuous: the overhang of the previous
                                            line is subtracted */
int recomp_overshoot(void) { return (int)(ng_cycles - line_target); }
/* cycle position in the current line: native code has counted the current instruction already; in an
   interpreter section ng_cycles stands before the Musashi step */
int recomp_line_pos(void)
{
    int p = (int)(ng_cycles - line_target) + ngl_cyc_line;
    return in_musashi ? p + ngl_musashi_insn_pos() : p;
}
/* position between instructions (the line loop's view) */
int recomp_line_now(void) { return (int)(ng_cycles - line_target) + ngl_cyc_line; }
/* the reset cycles count as spent in the line after the reset, as in Musashi: the line ends earlier on
   ng_cycles, and the following lines keep their full length */
void recomp_line_begin(void)
{
    line_target += ngl_cyc_line - reset_deficit;
    reset_deficit = 0;
}
void recomp_set_overshoot(int c) { line_target = ng_cycles - c; }

/* ---------- RAM code modules ---------------------------------------------------
 * Code that games copy into work RAM at runtime (World Heroes 2 / Thrash Rally: hooks at $10E900/$10EA00,
 * stubs at $1060E6; verified with a runtime watch). Profile and learning runs save a snapshot of
 * $100000-$10FFFF at the first miss; the translator builds a module "@RAM" from it (only from the entries)
 * including the bytes under its instructions. It is only activated if the RAM content there matches exactly;
 * if the game overwrites the code, write detection takes over. */
#define WRAM_LO 0x100000u
#define WRAM_HI 0x110000u
static uint64_t st_ram_activations;

static bool try_ram_modules(uint32_t pc)
{
    for (int i = 0; i < nmodules && i < 256; i++) {
        const ngl_module_t *m = &modules[i];
        if (!mod_bytes[i] || pc < m->base || pc >= m->base + m->size || strcmp(m->file, "@RAM")) continue;
        bool has = false;
        for (size_t k = 0; k < *m->count && !has; k++) has = m->table[k].addr == pc;
        if (!has) continue;
        const uint8_t *b = mod_bytes[i];
        bool same = true;
        for (size_t k = 0; k < mod_nranges[i] && same; k++)
            for (uint32_t a = mod_ranges[i][k][0]; a < mod_ranges[i][k][1] && same; a++, b++)
                same = ngl_ram[a & 0x1FFFFF] == *b;
        if (!same) continue;
        for (size_t k = 0; k < *m->count; k++)
            if (m->table[k].addr < 0x200000) fnmap[m->table[k].addr >> 1] = m->table[k].fn;
        for (size_t k = 0; k < mod_nranges[i]; k++)
            for (uint32_t a = mod_ranges[i][k][0]; a < mod_ranges[i][k][1] && a < 0x200000; a++) set_code_bit(a, true);
        code_pages_update();
        st_ram_activations++;
        return true;
    }
    return false;
}

/* work RAM snapshot for the translator (profile: --export-prg, learning: DIR/prg) */
static void ram_snapshot(uint32_t pc)
{
    static uint32_t seen[512]; static int nseen;
    if (pc < WRAM_LO || pc >= WRAM_HI || (!export_dir[0] && !learn_dir[0] && !profile)) return;
    uint32_t n = WRAM_HI - pc < 512 ? WRAM_HI - pc : 512;
    uint32_t h = recomp_hash(&ngl_ram[pc & 0x1FFFFF], n) ^ pc;
    for (int k = 0; k < nseen; k++) if (seen[k] == h) return;
    if (nseen < 512) seen[nseen++] = h;
    char p[800];
    const char *dirs[2] = { export_dir, learn_dir };
    for (int d = 0; d < 2; d++) {
        if (!dirs[d][0]) continue;
        if (d == 1) snprintf(p, sizeof p, "%s/prg", dirs[d]), plat_mkdir(p);
        snprintf(p, sizeof p, d == 1 ? "%s/prg/@RAM@100000_%06x_%08x.bin" : "%s/@RAM@100000_%06x_%08x.bin", dirs[d], pc, h);
        FILE *f = fopen(p, "rb");
        if (f) { fclose(f); continue; }
        if (!(f = fopen(p, "wb"))) continue;
        fwrite(&ngl_ram[WRAM_LO & 0x1FFFFF], 1, WRAM_HI - WRAM_LO, f);
        fclose(f);
        if (d == 1 && learn_file()) { fprintf(learn_f, "RAMCODE %06x %08x\n", pc, h); fflush(learn_f); learn_new++; }
    }
    if (profile) fprintf(profile, "RAMCODE %06x %08x\n", pc, h);
}

/* interrupt acceptance at an instruction boundary (CPU.pc 24 bits, ng_pc_hi set) */
static void accept_irq(void)
{
    int lvl = irq_level();
    if (lvl && (lvl > CPU.ipl || lvl == 7)) {
        int wait = ngl_irq_wait_cycles((int)(ng_cycles - line_target) + ngl_cyc_line);   /* E clock sync */
        ng_exception(ngl_irq_vector(lvl), CPU.pc | ng_pc_hi);
        ng_pc_hi = CPU.pc & 0xFF000000u;           /* the vector determines the upper byte (usually 0) */
        CPU.pc &= 0xFFFFFF;
        ng_cycles += 10 + wait;                    /* interrupt acceptance: 44 cycles like Musashi
                                                      (ng_exception counts 34) + E clock sync */
        CPU.ipl = (uint8_t)lvl;
        CPU.stopped = 0;
    }
}

/* run up to cycle pos of the current line (recomp_line_begin starts a line); the line may be split at events
   (raster timer), which the interpreter splits at the same points. ngl_seg_break ends the run after the
   current instruction (a timer write changed the next event). */
int recomp_run_to(int pos)
{
    int64_t start = ng_cycles, target = line_target - ngl_cyc_line + pos;
    while (ng_cycles < target && !ngl_seg_break) {
        /* upper PC byte as state (Musashi keeps the PC 32 bits wide; return addresses and exception frames
         * contain it), routines and lookup work with 24 bits */
        ng_pc_hi = CPU.pc & 0xFF000000u;
        CPU.pc &= 0xFFFFFF;
        sr_written = 0;
        accept_irq();
        if (CPU.stopped) {                            /* STOP: wait out the rest of the time slice like
                                                         Musashi */
            CPU.pc |= ng_pc_hi;
            ng_cycles = target;
            break;
        }
        uint32_t pc = CPU.pc;                         /* 24 bits for lookup and routines */
        if (pc >= 0xC00000 && pc < 0xD00000) {        /* BIOS-HLE */
            to_musashi();
            hle_instr_hook(pc);
            from_musashi();
            continue;                                  /* costs no cycles, as in the interpreter */
        }
        hle_break_check(pc);
        ng_func_t fn = lookup(pc);
        if (fn && verify_enabled) {
            ng_cpu_t s0 = CPU;
            int64_t c0 = ng_cycles; uint64_t i0 = ng_icount;
            nwlog[0] = nwlog[1] = 0; wl_side = 0; io_touched = false; ngl_verify = 1;
            ng_next_event = target;
            fn();
            ngl_verify = 0;
            ng_cpu_t s1 = CPU; int64_t c1 = ng_cycles; uint64_t n = ng_icount - i0;
            if (io_touched || n == 0) {
                /* restore RAM; Musashi for the cycle check (I/O writes suppressed) */
                for (int k = nwlog[0] - 1; k >= 0; k--) {
                    WLog *w = &wlog[0][k];
                    if (w->size == 1) ngl_ram[w->a] = (uint8_t)w->old; else { ngl_ram[w->a] = (uint8_t)(w->old >> 8); ngl_ram[w->a + 1] = (uint8_t)w->old; }
                }
                if (n) {
                    CPU = s0; to_musashi(); m68k_set_irq(0);
                    wl_side = 1; nwlog[1] = 0; ngl_verify = 1;
                    int mc = 0;
                    for (uint64_t k = 0; k < n; k++) mc += m68k_execute(1);
                    ngl_verify = 0;
                    if (mc != (int)(c1 - c0)) {
                        vf_iocycdiff++;
                        for (int k = 0; k < 64; k++)
                            if (io_pc[k] == pc || io_pc[k] == 0) { io_pc[k] = pc; io_n[k]++; io_d[k] = mc - (int)(c1 - c0); io_len[k] = (int)n; break; }
                    }
                    for (int k = nwlog[1] - 1; k >= 0; k--) {
                        WLog *w = &wlog[1][k];
                        if (w->size == 1) ngl_ram[w->a] = (uint8_t)w->old; else { ngl_ram[w->a] = (uint8_t)(w->old >> 8); ngl_ram[w->a + 1] = (uint8_t)w->old; }
                    }
                }
                CPU = s0; ng_cycles = c0; ng_icount = i0;
                fn();
                vf_skipped++;
                st_native_calls++; st_native_cycles += (uint64_t)(ng_cycles - c0);
                continue;
            }
            /* restore RAM, Musashi runs n instructions from s0 */
            for (int k = nwlog[0] - 1; k >= 0; k--) {
                WLog *w = &wlog[0][k];
                if (w->size == 1) ngl_ram[w->a] = (uint8_t)w->old; else { ngl_ram[w->a] = (uint8_t)(w->old >> 8); ngl_ram[w->a + 1] = (uint8_t)w->old; }
            }
            CPU = s0;
            to_musashi();
            m68k_set_irq(0);                       /* recompute without interrupts */
            wl_side = 1; ngl_verify = 1;
            int mcyc = 0;
            for (uint64_t k = 0; k < n; k++) mcyc += m68k_execute(1);
            ngl_verify = 0;
            from_musashi();
            ng_cpu_t s2 = CPU;
            bool bad = memcmp(s1.d, s2.d, sizeof s1.d) || memcmp(s1.a, s2.a, sizeof s1.a) || s1.pc != s2.pc ||
                       s1.x != s2.x || s1.n != s2.n || s1.z != s2.z || s1.v != s2.v || s1.c != s2.c || nwlog[0] != nwlog[1];
            for (int k = 0; !bad && k < nwlog[0]; k++)
                bad = wlog[0][k].a != wlog[1][k].a || wlog[0][k].v != wlog[1][k].v || wlog[0][k].size != wlog[1][k].size;
            if ((int)(c1 - c0) != mcyc) {
                vf_cycdiff++;
                /* remember the frequency per block (for timing diagnostics) */
                for (int k = 0; k < 64; k++) {
                    if (cd_pc[k] == pc || cd_pc[k] == 0) { cd_pc[k] = pc; cd_n[k]++; cd_d[k] = mcyc - (int)(c1 - c0); break; }
                }
            }
            vf_blocks++;
            if (bad && vf_mismatch++ < 20) {
                port_log("VERIFY MISMATCH block %06x (%llu instructions, f%llu): PC native %06x / Musashi %06x\n", pc,
                         (unsigned long long)n, (unsigned long long)ng->frame, s1.pc, s2.pc);
                for (int r = 0; r < 8; r++) {
                    if (s1.d[r] != s2.d[r]) port_log("   D%d %08x / %08x\n", r, s1.d[r], s2.d[r]);
                    if (s1.a[r] != s2.a[r]) port_log("   A%d %08x / %08x\n", r, s1.a[r], s2.a[r]);
                }
                port_log("   XNZVC %d%d%d%d%d / %d%d%d%d%d, Writes %d / %d\n", s1.x, s1.n, s1.z, s1.v, s1.c,
                         s2.x, s2.n, s2.z, s2.v, s2.c, nwlog[0], nwlog[1]);
            }
            /* the Musashi result is authoritative (RAM has already been written by Musashi) */
            ng_cycles = c0 + mcyc;
            st_native_calls++; st_native_cycles += (uint64_t)mcyc;
            continue;
        }
        if (fn) {
            int64_t c0 = ng_cycles;
            ng_next_event = target;
            bad_dispatch_flag = 0;
            last_native = pc;                       /* origin for the MISS diagnostics (routine it came from) */
            fn();
            if (bad_dispatch_flag && ng_cycles == c0) goto fallback;   /* address without an entry: interpreter */
            st_native_calls++;
            st_native_cycles += (uint64_t)(ng_cycles - c0);
            continue;
        }
        /* Execute simple untranslated instructions in RAM directly: RAM jump vectors and stubs that games
         * build at runtime (Sengoku 2 $10D894: jmp abs.l; ADK games: hooks $10E900 = rts, $10EA00 = rte and
         * stubs "jsr abs.l; nop x3; jmp abs.l" at $1060E6, World Heroes 2 $01BABE; verified with a runtime
         * watch). Cycles like Musashi (68000): nop 4, rts 16, rte 20, jmp (xxx).L 12, jsr (xxx).L 20.
         * Everything else (and odd targets, rte in user mode) is handled by the interpreter. */
        if (!fn && pc < 0x200000) {
            uint16_t op = (uint16_t)(ngl_ram[pc] << 8 | ngl_ram[pc + 1]);
            uint32_t t = (uint32_t)ngl_ram[pc + 2] << 24 | (uint32_t)ngl_ram[pc + 3] << 16 |
                         (uint32_t)ngl_ram[pc + 4] << 8 | ngl_ram[pc + 5];   /* full value like Musashi */
            int c = 0;
            static int ram_mask = -1;                 /* diagnostics: NGL_RAMOPS=bit mask (1 nop,2 jmp,4 jsr,8 rts,16 rte) */
            if (ram_mask < 0) { const char *e = getenv("NGL_RAMOPS"); ram_mask = e ? atoi(e) : 31; }
            if (!(ram_mask & 1) && op == 0x4E71) op = 0;
            if (!(ram_mask & 2) && op == 0x4EF9) op = 0;
            if (!(ram_mask & 4) && op == 0x4EB9) op = 0;
            if (!(ram_mask & 8) && op == 0x4E75) op = 0;
            if (!(ram_mask & 16) && op == 0x4E73) op = 0;
            if (op == 0x4E71) { CPU.pc = (pc + 2) | ng_pc_hi; c = 4; }
            else if (op == 0x4EF9 && !(t & 1)) { CPU.pc = t; c = 12; }
            else if (op == 0x4EB9 && !(t & 1)) { ng_push32((pc + 6) | ng_pc_hi); CPU.pc = t; c = 20; }
            else if (op == 0x4E75) { CPU.pc = ng_pop32(); c = 16; }
            else if (op == 0x4E73 && CPU.s) { uint16_t sr = ng_pop16(); CPU.pc = ng_pop32(); ng_set_sr(sr); c = 20; }
            if (c) c += op == 0x4E71 ? NGL_WZD(pc) : NGL_WZD(CPU.pc) + NGL_WZD(CPU.pc + 2)   /* wait states: */
                        + (op == 0x4EF9 || op == 0x4EB9 ? NGL_WZD(pc) : 0);   /* fetch / refill (m68kcpu.c) */
            if (c && !(CPU.pc & 1)) {
                ng_cycles += c;
                st_native_cycles += (uint64_t)c;
                st_trampolines++;
                continue;
            }
            if (c) { /* odd target: the state has already changed - only possible with rts/rte, continue in
                        the interpreter like Musashi (address error) */ ng_cycles += c; continue; }
        }
    fallback:
        if (pc >= WRAM_LO && pc < WRAM_HI && try_ram_modules(pc)) continue;   /* copied code: RAM module */
        ram_snapshot(pc);
        /* fallback: Musashi up to the next translated address */
        if (nmiss < 4096) {
            bool seen = false;
            for (int i = 0; i < nmiss && !seen; i++) seen = miss_pc[i] == pc;
            if (!seen) {
                miss_pc[nmiss++] = pc;
                if (profile) fprintf(profile, "MISS %06x %06x\n", pc, last_native);
                learn_miss(pc, last_native);
            }
        }
        to_musashi();
        m68k_set_irq(irq_level());
        in_musashi = true;
        int64_t c0 = ng_cycles;
        do {                                           /* instruction by instruction up to the next
                                                          translation */
            int done = m68k_execute(1);
            ng_cycles += done > 0 ? done : 4;
            pc = m68k_get_reg(NULL, M68K_REG_PC) & 0xFFFFFF;
        } while (ng_cycles < target && !ngl_seg_break && !lookup(pc) && !(pc >= 0xC00000 && pc < 0xD00000));
        in_musashi = false;
        from_musashi();
        sr_written = 0;                                /* Musashi took unmasked interrupts itself */
        st_fallback_slices++;
        int done = (int)(ng_cycles - c0);
        st_fallback_cycles += (uint64_t)(done > 0 ? done : 4);
    }
    if (sr_written) {                                 /* the last instruction wrote SR: take what it unmasked */
        sr_written = 0;
        ng_pc_hi = CPU.pc & 0xFF000000u;
        CPU.pc &= 0xFFFFFF;
        accept_irq();
        CPU.pc |= ng_pc_hi;
    }
    return (int)(ng_cycles - start);
}

void recomp_stats(void)
{
    if (verify_enabled)
        port_log("verify: %llu blocks checked, %llu mismatches, %llu with a different cycle count, %llu skipped due to I/O\n",
                 (unsigned long long)vf_blocks, (unsigned long long)vf_mismatch, (unsigned long long)vf_cycdiff, (unsigned long long)vf_skipped);
    if (verify_enabled) port_log("verify: %llu I/O blocks with a different cycle count\n", (unsigned long long)vf_iocycdiff);
    for (int k = 0; verify_enabled && k < 64 && io_pc[k]; k++)
        if (io_n[k] > 0) port_log("verify: I/O block %06x (%d instructions): %llu times, Musashi-native = %d\n", io_pc[k], io_len[k], (unsigned long long)io_n[k], io_d[k]);
    for (int k = 0; verify_enabled && k < 64 && cd_pc[k]; k++)
        if (cd_n[k] > 0) port_log("verify: cycle difference block %06x: %llu times, Musashi-native = %d\n", cd_pc[k], (unsigned long long)cd_n[k], cd_d[k]);
    if (!enabled && !profile) return;
    double tot = (double)(st_native_cycles + st_fallback_cycles);
    port_log("recomp: %llu native calls, %llu interpreter sections, %.2f%% of cycles native, %d fallback addresses\n",
             (unsigned long long)st_native_calls, (unsigned long long)st_fallback_slices,
             tot > 0 ? 100.0 * (double)st_native_cycles / tot : 0.0, nmiss);
    if (st_code_writes) port_log("recomp: %llu writes into translated code, %llu routines handed to the interpreter\n",
                                 (unsigned long long)st_code_writes, (unsigned long long)st_invalidated);
    if (st_ram_activations) port_log("recomp: %llu activations of RAM modules\n", (unsigned long long)st_ram_activations);
    if (st_trampolines) port_log("recomp: %llu simple RAM instructions executed directly\n", (unsigned long long)st_trampolines);
    if (st_bad_dispatch) port_log("recomp: %llu invalid dispatches (address without an entry)\n", (unsigned long long)st_bad_dispatch);
    if (profile) fflush(profile);
}

void recomp_add_cycles(int c) { ng_cycles += c; }
void recomp_request_exit(void) { ng_next_event = 0; }   /* native routine returns after the instruction */
void recomp_set_reset_deficit(int c) { reset_deficit = c; }
uint32_t recomp_current_pc(void) { return CPU.pc; }

void recomp_init(void)
{
    ngl_ram = ng->ram;
    rt_ready = true;
}

/* called by the cartridge code after every change of the bank base */
void recomp_bank_changed(void)
{
    if (!rt_ready || !ngl_cart) return;
    if (ng->prom_size <= 0x100000) { cur_tab = NULL; return; }   /* no bank area */
    uint32_t base = cart_bank_offset();
    if (base == cur_base) return;
    cur_base = base;
    for (int i = 0; i < nbanks; i++) if (banks[i].base == base) { cur_tab = banks[i].tab; return; }
    if (nbanks >= 256 || base >= ng->prom_size) { cur_tab = NULL; return; }
    BankTab *b = &banks[nbanks++];
    b->base = base;
    b->tab = enabled ? calloc(0x80000, sizeof *b->tab) : NULL;
    char nm[32];
    if (!(base & 0xFFFFF)) snprintf(nm, sizeof nm, "BANK%u", (base - 0x100000) >> 20);
    else snprintf(nm, sizeof nm, "BANKX%06x", base);
    uint32_t n = ng->prom_size - base < 0x100000 ? ng->prom_size - base : 0x100000;
    reg_tab = b->tab;
    recomp_on_load(nm, 0x200000, ng->prom + base, n);
    reg_tab = NULL;
    cur_tab = b->tab;
}

/* ---------- save states ---------------------------------------------------- */
void recomp_state(ngstate_t *s)
{
    ST_IO(s, line_target);
    ST_IO(s, reset_deficit);
    int n = nact;
    ST_IO(s, n);
    if (n < 0 || n > ACT_MAX) { st_fail(s); return; }
    st_io(s, act_log, sizeof *act_log * (size_t)n);
    if (!st_saving(s)) nact = n;
}

void recomp_state_loaded(void)
{
    if (!enabled) return;
    memset(fnmap, 0, 0x100000 * sizeof *fnmap);
    memset(codebits, 0, sizeof codebits);
    replaying = true;
    for (int i = 0; i < nact; i++) {
        const ActEvent *e = &act_log[i];
        if (e->kind == 0) activate_file(e->name, e->addr, e->size, e->hash);
        else ngl_code_write(e->addr);
    }
    replaying = false;
    code_pages_update();
    cur_base = 0xFFFFFFFF;                 /* re-select the bank table of the restored bank */
    recomp_bank_changed();
}
