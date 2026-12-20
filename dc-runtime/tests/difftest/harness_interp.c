/* Differential-test harness for the runtime's SH-4 interpreter
 * (runtime/src/interp.c): like harness_main.c, but each case carries its code
 * image, which is placed in RAM at 0x8C010000 and run with sh4_interp_run.
 *   harness_interp.exe input.bin output.bin    run cases
 *   harness_interp.exe --decode output.txt     dump the decoder table
 * Input per case: NWORDS state words, WIN_SIZE window bytes, u32 image length,
 * image bytes.  Output per case is identical to harness_main.c's. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sh4.h"
#include "sh4interp.h"

#define WIN_OFF 0x800000u
#define WIN_SIZE 0x1000u
#define GUARD 0x400u
#define NWORDS 72
#define CODE_OFF 0x010000u   /* gen.BASE = 0x8C010000 */
#define CODE_MAX 0x10000u

static unsigned g_flags;

uint32_t sh4_mmio_read(sh4_ctx *c, uint32_t addr, int size) { (void)c; (void)addr; (void)size; g_flags |= 1; return 0; }
void sh4_mmio_write(sh4_ctx *c, uint32_t addr, uint32_t val, int size) { (void)c; (void)addr; (void)val; (void)size; g_flags |= 2; }
void sh4_sq_flush(sh4_ctx *c, uint32_t addr) { (void)c; (void)addr; g_flags |= 4; }
uint8_t sh4_sq_mem[2][32];   /* sh4_write32's inline store-queue path (memory.c) */
void sh4_call(sh4_ctx *c, uint32_t target) { (void)c; (void)target; g_flags |= 8; }
void sh4_poll(sh4_ctx *c) { c->next_event = UINT64_MAX; }  /* timing is not under test */
void sh4_trapa(sh4_ctx *c, uint32_t imm, uint32_t pc) { (void)c; (void)imm; (void)pc; g_flags |= 16; }
void sh4_sleep(sh4_ctx *c, uint32_t pc) { (void)c; (void)pc; g_flags |= 32; }
void sh4_rte(sh4_ctx *c, uint32_t pc) { (void)c; (void)pc; g_flags |= 64; }
void sh4_illegal(sh4_ctx *c, uint32_t pc) { (void)c; (void)pc; g_flags |= 128; }
void sh4_bad_jump(sh4_ctx *c, uint32_t pc, uint32_t t) { (void)c; (void)pc; (void)t; g_flags |= 256; }
sh4_func sh4_lookup(uint32_t addr) { (void)addr; return NULL; }

static void load(sh4_ctx *c, const uint32_t *w) {
    int i, k = 0;
    for (i = 0; i < 16; i++) c->r[i] = w[k++];
    for (i = 0; i < 8; i++) c->rbank[i] = w[k++];
    c->t = w[k++]; c->s = w[k++]; c->q = w[k++]; c->m = w[k++];
    c->sr_rest = w[k++];
    c->gbr = w[k++]; c->vbr = w[k++]; c->ssr = w[k++]; c->spc = w[k++];
    c->sgr = w[k++]; c->dbr = w[k++];
    c->mach = w[k++]; c->macl = w[k++]; c->pr = w[k++];
    c->fpscr = w[k++]; c->fpul = w[k++];
    for (i = 0; i < 16; i++) c->fr[i].u = w[k++];
    for (i = 0; i < 16; i++) c->xf[i].u = w[k++];
}

static void store(const sh4_ctx *c, uint32_t *w) {
    int i, k = 0;
    for (i = 0; i < 16; i++) w[k++] = c->r[i];
    for (i = 0; i < 8; i++) w[k++] = c->rbank[i];
    w[k++] = c->t; w[k++] = c->s; w[k++] = c->q; w[k++] = c->m;
    w[k++] = c->sr_rest;
    w[k++] = c->gbr; w[k++] = c->vbr; w[k++] = c->ssr; w[k++] = c->spc;
    w[k++] = c->sgr; w[k++] = c->dbr;
    w[k++] = c->mach; w[k++] = c->macl; w[k++] = c->pr;
    w[k++] = c->fpscr; w[k++] = c->fpul;
    for (i = 0; i < 16; i++) w[k++] = c->fr[i].u;
    for (i = 0; i < 16; i++) w[k++] = c->xf[i].u;
}

static int run_one(sh4_ctx *c) {
#ifdef _MSC_VER
    __try { sh4_interp_run(c, 0x8C000000u + CODE_OFF); } __except (1) { return 1; }
#else
    sh4_interp_run(c, 0x8C000000u + CODE_OFF);
#endif
    return 0;
}

int main(int argc, char **argv) {
    FILE *in, *out;
    uint32_t n, i;
    uint8_t *ram;
    if (argc == 3 && strcmp(argv[1], "--decode") == 0) {
        out = fopen(argv[2], "w");
        if (!out) { perror("open"); return 2; }
        for (i = 0; i < 65536; i++) {
            int dn, dm, imm;
            const char *nm = sh4_interp_decode(i, &dn, &dm, &imm);
            if (nm) fprintf(out, "%s %d %d %d\n", nm, dn, dm, imm);
            else fprintf(out, "-\n");
        }
        fclose(out);
        return 0;
    }
    if (argc != 3) { fprintf(stderr, "usage: harness_interp in out | --decode out\n"); return 2; }
    in = fopen(argv[1], "rb");
    out = fopen(argv[2], "wb");
    if (!in || !out) { perror("open"); return 2; }
    if (fread(&n, 4, 1, in) != 1) return 2;
    ram = (uint8_t *)calloc(1, 16u << 20);
    for (i = 0; i < n; i++) {
        uint32_t w[NWORDS], flags, len;
        sh4_ctx c;
        memset(&c, 0, sizeof c);
        if (fread(w, 4, NWORDS, in) != NWORDS) return 3;
        memset(ram + WIN_OFF - GUARD, 0, WIN_SIZE + 2 * GUARD);
        if (fread(ram + WIN_OFF, 1, WIN_SIZE, in) != WIN_SIZE) return 3;
        if (fread(&len, 4, 1, in) != 1 || len > CODE_MAX) return 3;
        memset(ram + CODE_OFF, 0, CODE_MAX);
        if (fread(ram + CODE_OFF, 1, len, in) != len) return 3;
        load(&c, w);
        c.ram = ram;
        sh4_set_fpscr(&c, c.fpscr);   /* reset host FP mode (fpscr is 0 at entry) */
        g_flags = 0;
        if (run_one(&c)) g_flags |= 0x10000;
        flags = g_flags;
        store(&c, w);
        fwrite(w, 4, NWORDS, out);
        fwrite(&flags, 4, 1, out);
        fwrite(ram + WIN_OFF - GUARD, 1, WIN_SIZE + 2 * GUARD, out);
    }
    fclose(out);
    return 0;
}
