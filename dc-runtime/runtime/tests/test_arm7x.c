/* The ahead-of-time ARM7 translation (arm7x.c + recomp/arm7_recomp.py)
 * against the interpreter, on a synthetic program written at build time by
 * tests/arm7x/make_test_image.py and translated by the same generator as
 * the sound driver (no game data needed).
 *
 * The same schedule (cycle budgets carried like aica.c's per-sample budget,
 * an external FIQ line, "SH-4" writes into translated code and their
 * restoration, a batch check before runs) is replayed three times from the
 * same start: interpreter only, translation, and the lockstep check.  The
 * final CPU state, sound RAM, total cycles and the hash of every bus access
 * (address, width, value, in order) must be identical, the lockstep check
 * must report no difference, and the translated run must have used the
 * translation, the interpreter fallback for untranslated entries and the
 * chunk invalidation for modified code.
 *
 * args: none */
#include "arm7.h"
#include "arm7x.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const arm7x_image arm7x_test_image;

#define RAM_SIZE 0x200000u

static int g_fail, g_checks;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; \
    fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); \
    fprintf(stderr, "\n"); } } while (0)

static uint8_t ram[RAM_SIZE];
static arm7 cpu;
static uint64_t bus_hash, bus_n;
static uint32_t bus_ctr;

static void mix(uint32_t kind, uint32_t a, uint32_t v) {
    bus_hash = (bus_hash ^ kind) * 0x100000001B3ull;
    bus_hash = (bus_hash ^ a) * 0x100000001B3ull;
    bus_hash = (bus_hash ^ v) * 0x100000001B3ull;
    bus_n++;
}
static uint32_t rd_val(uint32_t a) {
    bus_ctr++;
    return (bus_ctr * 0x9E3779B9u) ^ a;
}
static void wr_effect(uint32_t a, uint32_t v) {
    if ((a & 0xFF) == 0x14) arm7_set_fiq(&cpu, (int)(v & 1));   /* raise / drop FIQ */
    if ((a & 0xFF) == 0x10) arm7_set_fiq(&cpu, 0);              /* acknowledge */
}
static uint32_t b_r32(void *u, uint32_t a) { (void)u; uint32_t v = rd_val(a); mix(1, a, v); return v; }
static uint16_t b_r16(void *u, uint32_t a) { (void)u; uint32_t v = rd_val(a) & 0xFFFF; mix(2, a, v); return (uint16_t)v; }
static uint8_t b_r8(void *u, uint32_t a) { (void)u; uint32_t v = rd_val(a) & 0xFF; mix(3, a, v); return (uint8_t)v; }
static void b_w32(void *u, uint32_t a, uint32_t v) { (void)u; mix(4, a, v); wr_effect(a, v); }
static void b_w16(void *u, uint32_t a, uint16_t v) { (void)u; mix(5, a, v); wr_effect(a, v); }
static void b_w8(void *u, uint32_t a, uint8_t v) { (void)u; mix(6, a, v); wr_effect(a, v); }

static uint32_t rng;
static uint32_t rnd(void) {
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

typedef struct {
    arm7 cpu;
    uint64_t ram_hash, bus_hash, bus_n, spent;
    arm7x_stats st;
} result;

static uint64_t hash_bytes(const uint8_t *p, size_t n) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

static void run(int mode, int steps, result *out) {
    memset(ram, 0, sizeof ram);
    memcpy(ram, arm7x_test_image.words, arm7x_test_image.size);
    arm7_bus bus = {NULL, b_r32, b_r16, b_r8, b_w32, b_w16, b_w8};
    arm7_init(&cpu, ram, RAM_SIZE - 1, 0x800000u, &bus);
    arm7x_init(&cpu, &arm7x_test_image);
    arm7x_set_mode(mode);
    bus_hash = 0;
    bus_n = 0;
    bus_ctr = 0;
    rng = 0x12345678u;
    int budget = 0;
    uint64_t spent = 0;
    uint32_t patched = 0, patched_old = 0;
    const arm7x_image *img = &arm7x_test_image;
    for (int i = 0; i < steps; i++) {
        uint32_t r = rnd();
        if ((r & 31) == 0) {   /* a new batch: the check aica.c makes before each */
            if ((r >> 5) % 61 == 0 && img->nchunks) {
                /* an "SH-4" write into a translated word, undone a while later */
                if (patched) {
                    memcpy(ram + patched, &patched_old, 4);
                    patched = 0;
                } else {
                    const arm7x_chunk *c = &img->chunks[(r >> 11) % img->nchunks];
                    patched = c->lo + 4u * ((r >> 20) % ((c->hi - c->lo) / 4));
                    memcpy(&patched_old, ram + patched, 4);
                    uint32_t nw = 0xE1A00000u;   /* mov r0, r0 */
                    memcpy(ram + patched, &nw, 4);
                }
            }
            arm7x_verify();
        }
        if ((r >> 8) % 97 == 0) arm7_set_fiq(&cpu, (int)((r >> 16) & 1));   /* the timers' FIQ */
        budget += 1 + (int)((r >> 17) % (700 * ARM7_COST_ONE));   /* eighths, any fraction */
        if (budget > 0) {
            int s = arm7x_run(&cpu, budget);
            budget -= s;
            spent += (uint64_t)s;
        }
    }
    out->cpu = cpu;
    out->ram_hash = hash_bytes(ram, sizeof ram);
    out->bus_hash = bus_hash;
    out->bus_n = bus_n;
    out->spent = spent;
    arm7x_get_stats(&out->st);
}

static int same(const result *x, const result *y, const char *what) {
    char why[128] = "";
    if (memcmp(x->cpu.r, y->cpu.r, sizeof x->cpu.r)) {
        for (int i = 0; i < 16; i++)
            if (x->cpu.r[i] != y->cpu.r[i]) { snprintf(why, sizeof why, "r%d 0x%08X vs 0x%08X", i, x->cpu.r[i], y->cpu.r[i]); break; }
    } else if (x->cpu.cpsr != y->cpu.cpsr || x->cpu.spsr != y->cpu.spsr) snprintf(why, sizeof why, "cpsr/spsr");
    else if (memcmp(x->cpu.bank13, y->cpu.bank13, sizeof x->cpu.bank13) || memcmp(x->cpu.spsr_bank, y->cpu.spsr_bank, sizeof x->cpu.spsr_bank) ||
             memcmp(x->cpu.usr8, y->cpu.usr8, sizeof x->cpu.usr8) || memcmp(x->cpu.fiq8, y->cpu.fiq8, sizeof x->cpu.fiq8))
        snprintf(why, sizeof why, "banked registers");
    else if (x->cpu.instructions != y->cpu.instructions || x->cpu.undefined != y->cpu.undefined)
        snprintf(why, sizeof why, "instructions %llu vs %llu", (unsigned long long)x->cpu.instructions,
                 (unsigned long long)y->cpu.instructions);
    else if (x->cpu.fiq_line != y->cpu.fiq_line) snprintf(why, sizeof why, "FIQ line");
    else if (x->spent != y->spent) snprintf(why, sizeof why, "cycles %llu vs %llu", (unsigned long long)x->spent, (unsigned long long)y->spent);
    else if (x->bus_n != y->bus_n || x->bus_hash != y->bus_hash) snprintf(why, sizeof why, "bus accesses %llu vs %llu", (unsigned long long)x->bus_n, (unsigned long long)y->bus_n);
    else if (x->ram_hash != y->ram_hash) snprintf(why, sizeof why, "sound RAM");
    CHECK(!why[0], "%s differs from the interpreter: %s", what, why);
    return !why[0];
}

static int run_model(int model) {
    arm7_set_cost_model(model);
    const char *mn = model == ARM7_COST_HW ? "hw" : "current";
    static result ri, rt, rl;
    const int steps = 60000;
    run(ARM7X_INTERP, steps, &ri);
    run(ARM7X_TRANSLATED, steps, &rt);
    run(ARM7X_LOCKSTEP, steps, &rl);
    printf("test_arm7x [%s costs]: %u instructions in %u chunks; %llu instructions, %llu cycles, %llu bus accesses, %u FIQs, %llu SWI/UND\n",
           mn, arm7x_test_image.ninsns, arm7x_test_image.nchunks, (unsigned long long)ri.cpu.instructions,
           (unsigned long long)ri.spent, (unsigned long long)ri.bus_n, ri.cpu.fiq8[0], (unsigned long long)ri.cpu.undefined);
    printf("test_arm7x [%s costs]: translated run: %llu translated, %llu interpreted, %llu untranslated entries, %llu invalidations\n",
           mn, (unsigned long long)rt.st.translated, (unsigned long long)rt.st.interpreted,
           (unsigned long long)rt.st.uncovered_entries, (unsigned long long)rt.st.invalidations);
    printf("test_arm7x [%s costs]: lockstep: %llu runs, %llu instructions compared, %llu differences\n",
           mn, (unsigned long long)rl.st.ls_runs, (unsigned long long)rl.st.ls_instructions, (unsigned long long)rl.st.ls_diffs);
    same(&ri, &rt, "translated run");
    same(&ri, &rl, "lockstep run");
    CHECK(rl.st.ls_diffs == 0, "lockstep reported %llu differences", (unsigned long long)rl.st.ls_diffs);
    CHECK(rt.st.translated > rt.st.interpreted, "translation barely used (%llu translated, %llu interpreted)",
          (unsigned long long)rt.st.translated, (unsigned long long)rt.st.interpreted);
    CHECK(rt.st.uncovered_entries > 0, "no untranslated entry was taken");
    CHECK(rt.st.invalidations > 0, "no chunk was invalidated");
    CHECK(ri.cpu.fiq8[0] > 0, "no FIQ was taken");
    return 0;
}

int main(void) {
    if (!arm7x_test_image.name || !arm7x_test_image.nchunks) {
        printf("test_arm7x: SKIP (no translated test image)\n");
        return 0;
    }
    run_model(ARM7_COST_CURRENT);
    run_model(ARM7_COST_HW);
    printf("test_arm7x: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
