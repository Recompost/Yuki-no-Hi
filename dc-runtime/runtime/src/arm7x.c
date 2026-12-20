/* Dispatcher for the ahead-of-time translated ARM7 sound driver, with the
 * interpreter as the fallback, the store watch that keeps the translation
 * honest, the interpreter/translation lockstep check and coverage counters.
 * See arm7x.h for the design. */
#include "arm7x.h"
#define ARM7_EXEC_TU x   /* arm7_exec.h's local helpers: arm7_set_mode_x etc. */
#include "arm7_exec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the store watch (arm7_exec.h) ---- */
arm7_watch_t arm7_watch;            /* span 0: nothing watched */

static const arm7x_image *g_img;
static int g_mode = ARM7X_INTERP;
static arm7 *g_cpu;
static uint8_t *g_ram;
static uint32_t g_ram_bytes;

static uint32_t g_nwords;            /* image words covered by the tables */
arm7x_fn *arm7x_table;               /* per image word: its chunk's function while valid, else NULL */
static uint8_t *g_code_map;          /* per image word: 1 = a translated instruction word */
uint8_t *arm7x_chunk_ok;             /* per chunk: its words match */
static uint8_t *g_seen;              /* per chunk: has matched once */
static uint32_t g_nvalid;
int arm7x_depth;                     /* nested translated BL calls */
int arm7x_dirty;                     /* a store hit a translated word: re-check before the next entry */
static struct { uint32_t lo, hi; } *g_ranges;   /* contiguous runs of chunk words, for the batch check */
static uint32_t g_nranges;

static arm7x_stats S;
static int g_log_changes = 16;       /* chunk validity changes printed */

/* ---- coverage: entries the interpreter had to take inside the image ---- */
static const char *g_cov_path;
static uint32_t *g_cov;              /* per image word: times entered without a translation */

/* ---- lockstep ---- */
typedef struct { uint8_t write, width; uint32_t addr, val; int fiq_after; } io_rec;
typedef struct { uint32_t off; uint8_t size; uint8_t old[4]; } st_rec;
static int g_logging;
static st_rec *g_st;
static uint32_t g_nst, g_cap_st;
static io_rec *g_io;
static uint32_t g_nio, g_cap_io, g_io_pos;
static int g_io_bad;
static char g_io_why[160];
static arm7_bus g_real_bus;
static uint8_t *g_all_map;           /* all ones: lockstep watches every word */
static uint32_t *g_stamp;
static uint8_t *g_val;
static uint32_t g_gen;
static int g_ls_printed;

static void chunk_set(uint32_t ci, int valid) {
    const arm7x_chunk *c = &g_img->chunks[ci];
    if (arm7x_chunk_ok[ci] == valid) return;
    arm7x_chunk_ok[ci] = (uint8_t)valid;
    g_nvalid += valid ? 1 : (uint32_t)-1;
    for (uint32_t w = c->lo >> 2; w < c->hi >> 2; w++) arm7x_table[w] = valid ? c->fn : NULL;
    if (!valid) S.invalidations++;
    /* the first match (the driver's upload) is reported by arm7x_on_reset */
    if (valid && !g_seen[ci]) { g_seen[ci] = 1; return; }
    if (g_log_changes > 0) {
        g_log_changes--;
        fprintf(stderr, "[arm7x] chunk 0x%05X-0x%05X %s\n", c->lo, c->hi,
                valid ? "matches its translation again" : "changed in sound RAM: interpreted until it matches");
    }
}

static int chunk_matches(uint32_t ci) {
    const arm7x_chunk *c = &g_img->chunks[ci];
    return memcmp(g_ram + c->lo, (const uint8_t *)g_img->words + c->lo, c->hi - c->lo) == 0;
}

static void recheck_all(void) {
    arm7x_dirty = 0;
    for (uint32_t i = 0; i < g_img->nchunks; i++) chunk_set(i, chunk_matches(i));
}

void arm7x_verify(void) {
    if (!g_nwords || g_mode == ARM7X_INTERP) return;
    S.verifies++;
    if (g_nvalid == g_img->nchunks && !arm7x_dirty) {
        uint32_t i = 0;
        for (; i < g_nranges; i++)
            if (memcmp(g_ram + g_ranges[i].lo, (const uint8_t *)g_img->words + g_ranges[i].lo,
                       g_ranges[i].hi - g_ranges[i].lo)) break;
        if (i == g_nranges) return;
    }
    recheck_all();
}

static uint64_t fnv1a(const uint8_t *p, uint32_t n) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < n; i++) { h ^= p[i]; h *= 0x100000001B3ull; }
    return h;
}

void arm7x_on_reset(void) {
    if (!g_img || !g_img->name || g_mode == ARM7X_INTERP) return;
    uint64_t h = fnv1a(g_ram, g_img->size);
    arm7x_verify();
    fprintf(stderr, "[arm7x] ARM7 reset: sound RAM 0x0-0x%X %s %s (FNV-1a %016llX); %u of %u translated chunks match\n",
            g_img->size, h == g_img->hash ? "is" : "is not", g_img->name, (unsigned long long)h, g_nvalid,
            g_img->nchunks);
}

void arm7_watch_hit(uint32_t off, unsigned size) {
    if (g_logging) {
        if (g_nst == g_cap_st) {
            g_cap_st = g_cap_st ? g_cap_st * 2 : 4096;
            g_st = (st_rec *)realloc(g_st, g_cap_st * sizeof *g_st);
        }
        st_rec *r = &g_st[g_nst++];
        r->off = off;
        r->size = (uint8_t)size;
        memcpy(r->old, g_ram + off, size);
    }
    uint32_t w = off >> 2;
    if (w < g_nwords && g_code_map[w]) arm7x_dirty = 1;
}

/* ---- the dispatcher ---- */
static int dispatch(arm7 *a, int cycles) {
    int spent = 0;
    uint64_t i0 = a->instructions, tr = 0;
    while (spent < cycles) {
        if (arm7x_dirty) recheck_all();
        uint32_t pc = a->r[15];
        arm7x_fn f = NULL;
        if (pc < g_nwords * 4u && !(a->fiq_line && !(a->cpsr & ARM7_F))) {
            f = arm7x_table[pc >> 2];
            if (!f && !(pc & 3)) {
                S.uncovered_entries++;
                if (g_cov && g_cov[pc >> 2] != 0xFFFFFFFFu) g_cov[pc >> 2]++;
            }
        }
        if (f) {
            uint64_t n0 = a->instructions;
            S.dispatches++;
            spent = f(a, spent, cycles, 0);
            tr += a->instructions - n0;
        } else {
            spent += arm7_step(a);
        }
    }
    S.translated += tr;
    S.interpreted += a->instructions - i0 - tr;
    return spent;
}

/* ---- lockstep: the interpreter first with the real bus (recorded) and its
 * sound-RAM stores logged and then undone, the translation second against
 * the recording; compare everything ---- */
static void io_push(int write, int width, uint32_t addr, uint32_t val) {
    if (g_nio == g_cap_io) {
        g_cap_io = g_cap_io ? g_cap_io * 2 : 1024;
        g_io = (io_rec *)realloc(g_io, g_cap_io * sizeof *g_io);
    }
    io_rec *r = &g_io[g_nio++];
    r->write = (uint8_t)write;
    r->width = (uint8_t)width;
    r->addr = addr;
    r->val = val;
    r->fiq_after = g_cpu->fiq_line;
}
static uint32_t rec_r32(void *u, uint32_t ad) { uint32_t v = g_real_bus.read32(g_real_bus.user, ad); (void)u; io_push(0, 4, ad, v); return v; }
static uint16_t rec_r16(void *u, uint32_t ad) { uint16_t v = g_real_bus.read16(g_real_bus.user, ad); (void)u; io_push(0, 2, ad, v); return v; }
static uint8_t rec_r8(void *u, uint32_t ad) { uint8_t v = g_real_bus.read8(g_real_bus.user, ad); (void)u; io_push(0, 1, ad, v); return v; }
static void rec_w32(void *u, uint32_t ad, uint32_t v) { (void)u; g_real_bus.write32(g_real_bus.user, ad, v); io_push(1, 4, ad, v); }
static void rec_w16(void *u, uint32_t ad, uint16_t v) { (void)u; g_real_bus.write16(g_real_bus.user, ad, v); io_push(1, 2, ad, v); }
static void rec_w8(void *u, uint32_t ad, uint8_t v) { (void)u; g_real_bus.write8(g_real_bus.user, ad, v); io_push(1, 1, ad, v); }

static uint32_t replay(int write, int width, uint32_t addr, uint32_t val) {
    if (g_io_pos >= g_nio) {
        if (!g_io_bad++)
            snprintf(g_io_why, sizeof g_io_why, "extra bus %s%d 0x%08X (interpreter made %u accesses)",
                     write ? "W" : "R", width * 8, addr, g_nio);
        return 0;
    }
    io_rec *r = &g_io[g_io_pos++];
    if (r->write != write || r->width != width || r->addr != addr || (write && r->val != val)) {
        if (!g_io_bad++)
            snprintf(g_io_why, sizeof g_io_why, "bus access %u: translated %s%d 0x%08X=0x%X, interpreter %s%d 0x%08X=0x%X",
                     g_io_pos - 1, write ? "W" : "R", width * 8, addr, val, r->write ? "W" : "R", r->width * 8,
                     r->addr, r->val);
    }
    g_cpu->fiq_line = r->fiq_after;
    return r->val;
}
static uint32_t rep_r32(void *u, uint32_t ad) { (void)u; return replay(0, 4, ad, 0); }
static uint16_t rep_r16(void *u, uint32_t ad) { (void)u; return (uint16_t)replay(0, 2, ad, 0); }
static uint8_t rep_r8(void *u, uint32_t ad) { (void)u; return (uint8_t)replay(0, 1, ad, 0); }
static void rep_w32(void *u, uint32_t ad, uint32_t v) { (void)u; replay(1, 4, ad, v); }
static void rep_w16(void *u, uint32_t ad, uint16_t v) { (void)u; replay(1, 2, ad, v); }
static void rep_w8(void *u, uint32_t ad, uint8_t v) { (void)u; replay(1, 1, ad, v); }

static int same_cpu(const arm7 *x, const arm7 *y, char *why, size_t n) {
#define CMP(field) if (memcmp(&x->field, &y->field, sizeof x->field)) { snprintf(why, n, "%s differs", #field); return 0; }
    for (int i = 0; i < 16; i++)
        if (x->r[i] != y->r[i]) { snprintf(why, n, "r%d interpreter 0x%08X translated 0x%08X", i, x->r[i], y->r[i]); return 0; }
    if (x->cpsr != y->cpsr) { snprintf(why, n, "cpsr interpreter 0x%08X translated 0x%08X", x->cpsr, y->cpsr); return 0; }
    CMP(spsr) CMP(bank13) CMP(spsr_bank) CMP(usr8) CMP(fiq8) CMP(fiq_line) CMP(undefined)
    if (x->instructions != y->instructions) {
        snprintf(why, n, "instruction count interpreter %llu translated %llu", (unsigned long long)x->instructions,
                 (unsigned long long)y->instructions);
        return 0;
    }
#undef CMP
    return 1;
}

static int lockstep(arm7 *a, int cycles) {
    arm7 s0 = *a, s1;
    char why[200] = "";
    S.ls_runs++;
    /* 1: the interpreter, for real */
    g_real_bus = a->bus;
    arm7_bus rec = {NULL, rec_r32, rec_r16, rec_r8, rec_w32, rec_w16, rec_w8};
    a->bus = rec;
    g_nio = 0;
    g_nst = 0;
    g_logging = 1;
    int spent1 = arm7_run(a, cycles);
    uint32_t n1 = g_nst;
    s1 = *a;
    s1.bus = g_real_bus;
    /* the interpreter's final bytes, then undo its stores */
    g_gen += 2;
    uint32_t g1 = g_gen - 1, g2 = g_gen;
    for (uint32_t i = 0; i < n1; i++)
        for (uint32_t b = 0; b < g_st[i].size; b++) {
            uint32_t o = g_st[i].off + b;
            g_stamp[o] = g1;
            g_val[o] = g_ram[o];
        }
    for (uint32_t i = n1; i-- > 0;) memcpy(g_ram + g_st[i].off, g_st[i].old, g_st[i].size);
    /* 2: the translation against the recording */
    *a = s0;
    arm7_bus rep = {NULL, rep_r32, rep_r16, rep_r8, rep_w32, rep_w16, rep_w8};
    a->bus = rep;
    g_io_pos = 0;
    g_io_bad = 0;
    uint64_t tr0 = S.translated;
    int spent2 = dispatch(a, cycles);
    g_logging = 0;
    a->bus = g_real_bus;
    S.ls_instructions += a->instructions - s0.instructions;
    (void)tr0;
    int bad = 0;
    if (spent1 != spent2) { snprintf(why, sizeof why, "cycles interpreter %d translated %d", spent1, spent2); bad = 1; }
    else if (g_io_bad) { snprintf(why, sizeof why, "%s", g_io_why); bad = 1; }
    else if (g_io_pos != g_nio) {
        snprintf(why, sizeof why, "translated made %u bus accesses, interpreter %u", g_io_pos, g_nio);
        bad = 1;
    } else if (!same_cpu(&s1, a, why, sizeof why)) bad = 1;
    if (!bad) {
        /* the bytes the translation stored that the interpreter did not must be unchanged */
        for (uint32_t i = g_nst; i-- > n1;)
            for (uint32_t b = 0; b < g_st[i].size; b++) {
                uint32_t o = g_st[i].off + b;
                if (g_stamp[o] != g1) { g_stamp[o] = g2; g_val[o] = g_st[i].old[b]; }
            }
        for (uint32_t i = 0; i < g_nst && !bad; i++)
            for (uint32_t b = 0; b < g_st[i].size; b++) {
                uint32_t o = g_st[i].off + b;
                if (g_ram[o] != g_val[o]) {
                    snprintf(why, sizeof why, "sound RAM 0x%06X interpreter 0x%02X translated 0x%02X", o, g_val[o],
                             g_ram[o]);
                    bad = 1;
                    break;
                }
            }
    }
    if (bad) {
        S.ls_diffs++;
        if (g_ls_printed++ < 20)
            fprintf(stderr, "[arm7x] lockstep difference (run %llu, from pc 0x%08X cpsr 0x%08X, %d cycles): %s\n",
                    (unsigned long long)S.ls_runs, s0.r[15], s0.cpsr, cycles, why);
        /* continue from the interpreter's result: its bus accesses were the real ones */
        for (uint32_t i = g_nst; i-- > n1;) memcpy(g_ram + g_st[i].off, g_st[i].old, g_st[i].size);
        for (uint32_t i = 0; i < n1; i++)
            for (uint32_t b = 0; b < g_st[i].size; b++) g_ram[g_st[i].off + b] = g_val[g_st[i].off + b];
        /* g_val of interpreter bytes may have been overwritten above only for non-g1 stamps */
        *a = s1;
        arm7x_dirty = 1;
        return spent1;
    }
    return spent2;
}

int arm7x_run(arm7 *a, int cycles) {
    if (g_mode != ARM7X_INTERP && arm7x_dirty) recheck_all();
    if (g_mode == ARM7X_INTERP || !g_nvalid) {   /* nothing translated applies: the plain interpreter loop */
        uint64_t i0 = a->instructions;
        int spent = arm7_run(a, cycles);
        S.interpreted += a->instructions - i0;
        return spent;
    }
    if (g_mode == ARM7X_LOCKSTEP) return lockstep(a, cycles);
    return dispatch(a, cycles);
}

/* ---- set-up ---- */
static void watch_apply(void) {
    if (g_mode == ARM7X_LOCKSTEP && g_all_map) {
        arm7_watch.lo = 0;
        arm7_watch.span = g_ram_bytes;
        arm7_watch.map = g_all_map;
    } else if (g_mode != ARM7X_INTERP && g_nwords) {
        arm7_watch.lo = 0;
        arm7_watch.span = g_nwords * 4u;
        arm7_watch.map = g_code_map;
    } else {
        arm7_watch.lo = 0;
        arm7_watch.span = 0;
        arm7_watch.map = NULL;
    }
}

int arm7x_mode(void) { return g_mode; }

void arm7x_set_mode(int mode) {
    if (mode == ARM7X_LOCKSTEP && !g_all_map && g_ram_bytes) {
        g_all_map = (uint8_t *)malloc(g_ram_bytes / 4);
        g_stamp = (uint32_t *)calloc(g_ram_bytes, sizeof *g_stamp);
        g_val = (uint8_t *)calloc(g_ram_bytes, 1);
        if (!g_all_map || !g_stamp || !g_val) { fprintf(stderr, "[arm7x] lockstep: out of memory\n"); mode = ARM7X_TRANSLATED; }
        else memset(g_all_map, 1, g_ram_bytes / 4);
    }
    g_mode = g_nwords ? mode : ARM7X_INTERP;
    watch_apply();
    if (g_mode != ARM7X_INTERP) recheck_all();
}

static void cov_write(void) {
    if (!g_cov || !g_cov_path) return;
    FILE *f = fopen(g_cov_path, "w");
    if (!f) { fprintf(stderr, "[arm7x] cannot write %s\n", g_cov_path); return; }
    fprintf(f, "# ARM7 entry points taken by the interpreter inside %s (address, times)\n",
            g_img && g_img->name ? g_img->name : "the image");
    uint32_t n = 0;
    for (uint32_t w = 0; w < g_nwords; w++)
        if (g_cov[w]) { fprintf(f, "0x%05X %u\n", w * 4, g_cov[w]); n++; }
    fclose(f);
    fprintf(stderr, "[arm7x] coverage: %u untranslated entry points written to %s\n", n, g_cov_path);
}

void arm7x_get_stats(arm7x_stats *s) {
    *s = S;
    s->valid_chunks = g_nvalid;
    s->nchunks = g_img ? g_img->nchunks : 0;
}

void arm7x_summary(void) {
    if (!g_img || !g_img->name) return;
    uint64_t total = S.translated + S.interpreted;
    fprintf(stderr, "[arm7x] %s: %s; %llu of %llu ARM7 instructions translated (%.2f%%), %llu dispatches, "
                    "%llu untranslated entries in the image, %llu chunk invalidations, %u of %u chunks valid\n",
            g_img->name, g_mode == ARM7X_INTERP ? "interpreter (ILLBLEED_ARM7=interp)"
                         : g_mode == ARM7X_LOCKSTEP ? "lockstep check" : "translated",
            (unsigned long long)S.translated, (unsigned long long)total, total ? 100.0 * (double)S.translated / (double)total : 0.0,
            (unsigned long long)S.dispatches, (unsigned long long)S.uncovered_entries,
            (unsigned long long)S.invalidations, g_nvalid, g_img->nchunks);
    if (g_mode == ARM7X_LOCKSTEP)
        fprintf(stderr, "[arm7x] lockstep: %llu runs, %llu instructions compared, %llu differences\n",
                (unsigned long long)S.ls_runs, (unsigned long long)S.ls_instructions, (unsigned long long)S.ls_diffs);
    cov_write();
}

void arm7x_init(arm7 *a, const arm7x_image *img) {
    g_cpu = a;
    g_ram = a->ram;
    g_ram_bytes = a->ram_mask + 1;
    g_img = img;
    free(arm7x_table); free(g_code_map); free(g_seen); free(arm7x_chunk_ok); free(g_ranges); free(g_cov);
    arm7x_table = NULL; g_code_map = NULL; g_seen = NULL; arm7x_chunk_ok = NULL; g_ranges = NULL; g_cov = NULL;
    g_nwords = 0;
    g_nvalid = 0;
    g_nranges = 0;
    arm7x_dirty = 0;
    memset(&S, 0, sizeof S);
    int mode = ARM7X_TRANSLATED;
    const char *e = getenv("ILLBLEED_ARM7");
    if (e && *e) {
        if (!strcmp(e, "interp") || !strcmp(e, "0")) mode = ARM7X_INTERP;
        else if (!strcmp(e, "lockstep")) mode = ARM7X_LOCKSTEP;
        else if (strcmp(e, "translated") && strcmp(e, "1"))
            fprintf(stderr, "[arm7x] ILLBLEED_ARM7=%s not understood (interp, translated, lockstep)\n", e);
    }
    if (img && img->name && img->nchunks && img->size <= g_ram_bytes) {
        g_nwords = img->size / 4;
        arm7x_table = (arm7x_fn *)calloc(g_nwords, sizeof *arm7x_table);
        g_code_map = (uint8_t *)calloc(g_nwords, 1);
        arm7x_chunk_ok = (uint8_t *)calloc(img->nchunks, 1);
        g_seen = (uint8_t *)calloc(img->nchunks, 1);
        g_ranges = calloc(img->nchunks, sizeof *g_ranges);
        if (!arm7x_table || !g_code_map || !arm7x_chunk_ok || !g_seen || !g_ranges) {
            fprintf(stderr, "[arm7x] out of memory: interpreter only\n");
            g_nwords = 0;
        } else {
            for (uint32_t i = 0; i < img->nchunks; i++) {
                const arm7x_chunk *c = &img->chunks[i];
                for (uint32_t w = c->lo >> 2; w < c->hi >> 2; w++) g_code_map[w] = 1;
                if (g_nranges && g_ranges[g_nranges - 1].hi == c->lo) g_ranges[g_nranges - 1].hi = c->hi;
                else { g_ranges[g_nranges].lo = c->lo; g_ranges[g_nranges].hi = c->hi; g_nranges++; }
            }
            g_cov_path = getenv("ILLBLEED_ARM7_COVERAGE");
            if (g_cov_path && *g_cov_path) g_cov = (uint32_t *)calloc(g_nwords, sizeof *g_cov);
        }
    }
    arm7x_set_mode(mode);
    if (img && img->name)
        fprintf(stderr, "[arm7x] %s: %u instructions in %u chunks translated at build time; %s\n", img->name,
                img->ninsns, img->nchunks,
                g_mode == ARM7X_INTERP ? "interpreter forced (ILLBLEED_ARM7=interp)"
                : g_mode == ARM7X_LOCKSTEP ? "lockstep check against the interpreter (ILLBLEED_ARM7=lockstep)"
                : "used while the words in sound RAM match");
}
