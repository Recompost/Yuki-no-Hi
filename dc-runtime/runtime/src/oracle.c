/* Flycast oracle: guest-state capture at game-logic checkpoints.
 *
 * The translator emits `sh4rt_hook(c, 0xADDR);` at the entry of every
 * function listed in its --hooks file (config/oracle_hooks.txt for oracle
 * builds; none by default, so normal builds never reach this code).
 *
 * Environment (all optional except ILLBLEED_ORACLE):
 *   ILLBLEED_ORACLE=<dir>        enable; captures go to <dir> (created)
 *   ILLBLEED_ORACLE_AT=<spec>    checkpoints: `ADDR=RANGES[;ADDR=RANGES...]`,
 *                                RANGES = comma list of `n`, `a-b` or `a-b/step`
 *                                (k = 0-based entry count of ADDR).
 *                                Default `8C05E650=0-299` (the game's per-frame function).
 *   ILLBLEED_ORACLE_TRACE=1      also log every hooked entry to <dir>/trace.txt
 *   ILLBLEED_ORACLE_EXIT=0       keep running after the last checkpoint (default: exit)
 *   ILLBLEED_ORACLE_SETREGS=k=v,...  experiment: set registers at the first hooked
 *                                entry, before its capture (r0-r15, rb0-rb7, fpscr,
 *                                ssr, spc, macl, mach, fr0-fr15; hex values), e.g.
 *                                fpscr=00040000 to test a boot-state hypothesis
 *
 * Capture format (shared with tools/oracle/flycast_capture.py):
 *   manifest.txt      one line per checkpoint: `<seq> <ADDR> <k> <name>`
 *   <name>.regs       `key=hex32` lines (r0..r15, rb0..rb7 = inactive bank,
 *                     sr, gbr, vbr, ssr, spc, sgr, dbr, mach, macl, pr, pc,
 *                     fpscr, fpul, fr0..fr15, xf0..xf15; extra keys are info)
 *   <name>.ram        "ORAM" u32 version(1) u32 npages, then npages x
 *                     (u32 page index, 4096 bytes): the 4 KiB pages of the
 *                     16 MiB main RAM that differ from the previous checkpoint
 *                     in manifest order (the first one holds all pages).
 *   trace.txt         `<seq> <ADDR> <k> pr=<hex> r4=<hex> t=<hex> cyc=<dec>` per
 *                     hooked entry (t = TMU0 TCNT, the game's syTmr clock;
 *                     cyc = c->cycles)
 */
#include "sh4.h"
#include "sh4rt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#define oracle_mkdir(p) _mkdir(p)
#else
#include <sys/stat.h>
#include <unistd.h>
#define oracle_mkdir(p) mkdir((p), 0777)
#endif

#define RAM_SIZE 0x01000000u
#define PAGE 4096u
#define MAX_ADDRS 256
#define MAX_RANGES 64

typedef struct { uint32_t lo, hi, step; } range_t;
typedef struct {
    uint32_t addr;
    uint32_t count;                 /* entries so far */
    int nr;
    range_t r[MAX_RANGES];
} spec_t;

static int g_state;                 /* 0 = not initialised, 1 = on, -1 = off */
static char g_dir[1024];
static spec_t g_spec[MAX_ADDRS];
static int g_nspec;
static uint32_t g_other_count[MAX_ADDRS], g_other_addr[MAX_ADDRS];
static int g_nother;
static uint8_t *g_prev;             /* RAM at the previous checkpoint */
static uint32_t g_seq;
static uint64_t g_trace_seq;
static FILE *g_manifest, *g_trace;
static int g_exit = 1;

static void parse_spec(const char *s) {
    while (*s && g_nspec < MAX_ADDRS) {
        char *end;
        uint32_t addr = (uint32_t)strtoul(s, &end, 16);
        if (end == s || *end != '=') { fprintf(stderr, "oracle: bad ILLBLEED_ORACLE_AT near '%s'\n", s); return; }
        spec_t *sp = &g_spec[g_nspec++];
        memset(sp, 0, sizeof *sp);
        sp->addr = addr;
        s = end + 1;
        while (*s && *s != ';') {
            range_t r;
            r.lo = (uint32_t)strtoul(s, &end, 10);
            r.hi = r.lo;
            r.step = 1;
            s = end;
            if (*s == '-') { r.hi = (uint32_t)strtoul(s + 1, &end, 10); s = end; }
            if (*s == '/') { r.step = (uint32_t)strtoul(s + 1, &end, 10); s = end; if (!r.step) r.step = 1; }
            if (sp->nr < MAX_RANGES) sp->r[sp->nr++] = r;
            if (*s == ',') s++;
            else if (*s && *s != ';') { fprintf(stderr, "oracle: bad range near '%s'\n", s); return; }
        }
        if (*s == ';') s++;
    }
}

static void oracle_init(void) {
    const char *dir = getenv("ILLBLEED_ORACLE");
    if (!dir || !*dir) { g_state = -1; return; }
    snprintf(g_dir, sizeof g_dir, "%s", dir);
    oracle_mkdir(g_dir);
    const char *at = getenv("ILLBLEED_ORACLE_AT");
    parse_spec(at && *at ? at : "8C05E650=0-299");
    const char *ex = getenv("ILLBLEED_ORACLE_EXIT");
    if (ex && *ex == '0') g_exit = 0;
    char path[1100];
    snprintf(path, sizeof path, "%s/manifest.txt", g_dir);
    g_manifest = fopen(path, "w");
    const char *tr = getenv("ILLBLEED_ORACLE_TRACE");
    if (tr && *tr && *tr != '0') {
        snprintf(path, sizeof path, "%s/trace.txt", g_dir);
        g_trace = fopen(path, "w");
    }
    g_prev = (uint8_t *)malloc(RAM_SIZE);
    if (!g_manifest || !g_prev) { fprintf(stderr, "oracle: cannot write to %s\n", g_dir); g_state = -1; return; }
    fprintf(stderr, "oracle: capturing to %s (%d checkpoint address(es))\n", g_dir, g_nspec);
    g_state = 1;
}

static int wanted(const spec_t *sp, uint32_t k) {
    for (int i = 0; i < sp->nr; i++) {
        const range_t *r = &sp->r[i];
        if (k >= r->lo && k <= r->hi && (k - r->lo) % r->step == 0) return 1;
    }
    return 0;
}

static int finished(void) {
    for (int i = 0; i < g_nspec; i++)
        for (int j = 0; j < g_spec[i].nr; j++)
            if (g_spec[i].count <= g_spec[i].r[j].lo +   /* last k the range selects */
                    (g_spec[i].r[j].hi - g_spec[i].r[j].lo) / g_spec[i].r[j].step * g_spec[i].r[j].step)
                return 0;
    return 1;
}

static void put(FILE *f, const char *k, uint32_t v) { fprintf(f, "%s=%08X\n", k, v); }

static void write_regs(sh4_ctx *c, const char *name, uint32_t pc, uint32_t k) {
    char path[1200], key[16];
    snprintf(path, sizeof path, "%s/%s.regs", g_dir, name);
    FILE *f = fopen(path, "w");
    if (!f) return;
    for (int i = 0; i < 16; i++) { snprintf(key, sizeof key, "r%d", i); put(f, key, c->r[i]); }
    for (int i = 0; i < 8; i++) { snprintf(key, sizeof key, "rb%d", i); put(f, key, c->rbank[i]); }
    put(f, "sr", sh4_get_sr(c));
    put(f, "gbr", c->gbr); put(f, "vbr", c->vbr); put(f, "ssr", c->ssr); put(f, "spc", c->spc);
    put(f, "sgr", c->sgr); put(f, "dbr", c->dbr);
    put(f, "mach", c->mach); put(f, "macl", c->macl); put(f, "pr", c->pr); put(f, "pc", pc);
    put(f, "fpscr", c->fpscr); put(f, "fpul", c->fpul);
    for (int i = 0; i < 16; i++) { snprintf(key, sizeof key, "fr%d", i); put(f, key, c->fr[i].u); }
    for (int i = 0; i < 16; i++) { snprintf(key, sizeof key, "xf%d", i); put(f, key, c->xf[i].u); }
    fprintf(f, "info_k=%u\ninfo_cycles=%llu\n", k, (unsigned long long)c->cycles);
    fclose(f);
}

static void write_ram(sh4_ctx *c, const char *name) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s.ram", g_dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    uint32_t hdr[3] = {0x4D41524Fu /* "ORAM" */, 1, 0};
    fwrite(hdr, 4, 3, f);
    uint32_t n = 0;
    for (uint32_t p = 0; p < RAM_SIZE / PAGE; p++) {
        const uint8_t *cur = c->ram + p * PAGE;
        if (g_seq != 0 && memcmp(cur, g_prev + p * PAGE, PAGE) == 0) continue;
        fwrite(&p, 4, 1, f);
        fwrite(cur, 1, PAGE, f);
        memcpy(g_prev + p * PAGE, cur, PAGE);
        n++;
    }
    fseek(f, 8, SEEK_SET);
    fwrite(&n, 4, 1, f);
    fclose(f);
}

static void set_regs(sh4_ctx *c, const char *s) {
    while (*s) {
        char key[16];
        int n = 0;
        while (*s && *s != '=' && n < 15) key[n++] = *s++;
        key[n] = 0;
        if (*s != '=') break;
        char *end;
        uint32_t v = (uint32_t)strtoul(s + 1, &end, 16);
        s = *end == ',' ? end + 1 : end;
        int i;
        if (!strcmp(key, "fpscr")) sh4_set_fpscr(c, v);
        else if (!strcmp(key, "ssr")) c->ssr = v;
        else if (!strcmp(key, "spc")) c->spc = v;
        else if (!strcmp(key, "macl")) c->macl = v;
        else if (!strcmp(key, "mach")) c->mach = v;
        else if (sscanf(key, "rb%d", &i) == 1 && i >= 0 && i < 8) c->rbank[i] = v;
        else if (sscanf(key, "fr%d", &i) == 1 && i >= 0 && i < 16) c->fr[i].u = v;
        else if (sscanf(key, "r%d", &i) == 1 && i >= 0 && i < 16) c->r[i] = v;
        else { fprintf(stderr, "oracle: unknown register '%s' in ILLBLEED_ORACLE_SETREGS\n", key); continue; }
        fprintf(stderr, "oracle: set %s=%08X\n", key, v);
    }
}

#include "gamedesc.h"   /* the game's entry hooks (config/<game>/hooks.txt) */
static void hook_body(sh4_ctx *c, uint32_t addr);
/* Entry hooks run host code in the middle of guest code, outside the events
 * (sched.c checks the guest FP mode after those): the mode is checked after
 * each hook as well, not only at the next poll (review round 3 R3-8).  One
 * MXCSR read and compare; it writes MXCSR only if host code changed the
 * mode, which is then the guest's mode again (the emulation thread's MXCSR
 * otherwise always matches c->fpscr: sh4_set_fpscr, the fiber switches and
 * the state load keep it so), so no guest-visible change. */
void sh4rt_hook(sh4_ctx *c, uint32_t addr) {
    hook_body(c, addr);
    sh4rt_fp_check(c);
}
/* Exit hooks (config/<game>/hooks.txt `<addr> exit`): called at each rts of
 * the function, after its delay slot, so the hook sees its results (registers
 * and the memory it wrote) before the caller does. */
void sh4rt_hook_exit(sh4_ctx *c, uint32_t addr) {
    if (game_ops()->hook_exit) game_ops()->hook_exit(c, addr);
    sh4rt_fp_check(c);
}
static void hook_body(sh4_ctx *c, uint32_t addr) {
    if (game_ops()->hook && game_ops()->hook(c, addr)) return;   /* Illbleed: widescreen, free camera, assists; D2: d2_game.c */
    if (g_state == 0) {
        oracle_init();
        const char *sr = getenv("ILLBLEED_ORACLE_SETREGS");
        if (g_state > 0 && sr && *sr) set_regs(c, sr);
    }
    if (g_state < 0) return;
    spec_t *sp = NULL;
    uint32_t k;
    for (int i = 0; i < g_nspec; i++)
        if (g_spec[i].addr == addr) { sp = &g_spec[i]; break; }
    if (sp) {
        k = sp->count++;
    } else {
        int i;
        for (i = 0; i < g_nother; i++)
            if (g_other_addr[i] == addr) break;
        if (i == g_nother) {
            if (g_nother == MAX_ADDRS) return;
            g_other_addr[g_nother++] = addr;
        }
        k = g_other_count[i]++;
    }
    if (g_trace)   /* t = TMU0 TCNT (Shinobi's free-running syTmr count, once syTmrInit ran) */
        fprintf(g_trace, "%llu %08X %u pr=%08X r4=%08X t=%08X cyc=%llu\n", (unsigned long long)g_trace_seq++,
                addr, k, c->pr, c->r[4], sh4_mmio_read(c, 0xFFD8000Cu, 4), (unsigned long long)c->cycles);
    if (!sp || !wanted(sp, k)) return;

    char name[64];
    snprintf(name, sizeof name, "%08X_%06u", addr, k);
    write_regs(c, name, addr, k);
    write_ram(c, name);
    fprintf(g_manifest, "%u %08X %u %s\n", g_seq, addr, k, name);
    fflush(g_manifest);
    g_seq++;
    if (g_exit && finished()) {
        fprintf(stderr, "oracle: last checkpoint written (%u), exiting\n", g_seq);
        if (g_trace) fclose(g_trace);
        fclose(g_manifest);
        fflush(stderr);
        _exit(0);
    }
}
