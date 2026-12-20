/* Guest-state hashes for regression tests (tests/golden, tools/golden.py).
 *
 * A checkpoint hashes each area of guest-visible state separately, so a
 * mismatch says which area diverged:
 *   ram    main RAM, 16 MiB
 *   regs   the SH-4 context: R0-R15, the other bank, SR, GBR/VBR/SSR/SPC/SGR/DBR,
 *          MACH/MACL, PR, FPSCR, FPUL, FR and XF (not the cycle counter)
 *   vram   texture memory, 8 MiB (64-bit-path order), except the bytes the
 *          renderer has written (pvr_fb_written_mask): the soft and Vulkan
 *          backends rasterise differently, so the rendered picture differs
 *          between them by design
 *   fb     those rendered bytes (renderer dependent: printed, and compared by
 *          tools/golden.py only with --fb)
 *   aram   AICA sound RAM, 2 MiB
 *   aica   AICA registers 0x00700000-0x00707FFF read as 16-bit words, except
 *          0x2808-0x2817 (channel monitor / status: reading them has side effects)
 *   pvr    PVR registers 0x005F8000-0x005F9FFF (the register file's values)
 *   mmio   every other register the register file holds (Holly, SH-4 on-chip, ...)
 * plus cyc = c->cycles (guest time), printed as a number.
 *
 * Triggers:
 *   `hash <label>` in an input script (input_script.h), and
 *   ILLBLEED_HASH_AT=<list> of guest vblanks (`n`, `a-b`, `a-b/step`, comma
 *   separated): a checkpoint labelled v<N> at the first pad poll at or after
 *   each listed vblank N (the clock of input scripts, see maple_input.c).
 * Both run at the game's controller poll, a deterministic point in guest
 * execution: with ILLBLEED_RTC fixed, the hashes depend only on the guest
 * code path, not on the host (see tools/golden.py for what was checked).
 *
 * Output: a line `[hash] <label> v=<vblank> cyc=<n> ram=<hex> regs=<hex> ...`
 * on stderr, also appended to $ILLBLEED_HASH_OUT if set.
 * ILLBLEED_HASH_DUMP=<dir> also writes each checkpoint in the Flycast-oracle
 * capture format (manifest.txt, <label>.regs, <label>.ram; see
 * tools/oracle/oracle_fmt.py) plus raw <label>.vram/.aram/.aica/.pvr, so
 * tools/oracle/compare.py and tools/golden.py --diff can compare two runs.
 */
#include "sh4.h"
#include "sh4rt.h"
#include "pvr.h"
#include "aica.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define hash_mkdir(p) _mkdir(p)
#else
#include <sys/stat.h>
#define hash_mkdir(p) mkdir((p), 0777)
#endif

#define RAM_SIZE  0x01000000u
#define VRAM_SIZE 0x00800000u
#define ARAM_SIZE 0x00200000u
#define AICA_REGS 0x00008000u
#define PVR_REGS  0x800u          /* 32-bit registers from 0x005F8000 */
#define PAGE 4096u

/* FNV-1a over 64-bit words (sizes here are multiples of 8) */
static uint64_t fnv64(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    for (size_t i = 0; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, b + i, 8);
        h = (h ^ w) * 1099511628211ull;
    }
    for (size_t i = n & ~(size_t)7; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
#define FNV0 1469598103934665603ull

/* VRAM split by the renderer's mask: *fb gets the rendered bytes */
static uint64_t vram_hash(uint64_t *fb) {
    const uint8_t *v = sh4rt_vram(), *m = pvr_fb_written_mask();
    if (!m) { *fb = FNV0; return fnv64(FNV0, v, VRAM_SIZE); }
    uint64_t h = FNV0, f = FNV0;
    for (uint32_t i = 0; i < VRAM_SIZE; i += 8) {
        uint64_t w, k;
        memcpy(&w, v + i, 8);
        memcpy(&k, m + i, 8);
        if (!k) { h = (h ^ w) * 1099511628211ull; continue; }
        k *= 0xFF;   /* 0x01 bytes -> 0xFF */
        h = (h ^ (w & ~k)) * 1099511628211ull;
        f = (f ^ (w & k) ^ i) * 1099511628211ull;
    }
    *fb = f;
    return h;
}

static uint64_t mix64(uint64_t x) {
    x ^= x >> 33; x *= 0xFF51AFD7ED558CCDull;
    x ^= x >> 33; x *= 0xC4CEB9FE1A85EC53ull;
    return x ^ (x >> 33);
}

/* the context as a flat word list (the oracle .regs order, without pc) */
static int ctx_words(const sh4_ctx *c, uint32_t *w) {
    int k = 0;
    for (int i = 0; i < 16; i++) w[k++] = c->r[i];
    for (int i = 0; i < 8; i++) w[k++] = c->rbank[i];
    w[k++] = sh4_get_sr((sh4_ctx *)c);
    w[k++] = c->gbr; w[k++] = c->vbr; w[k++] = c->ssr; w[k++] = c->spc;
    w[k++] = c->sgr; w[k++] = c->dbr;
    w[k++] = c->mach; w[k++] = c->macl; w[k++] = c->pr;
    w[k++] = c->fpscr; w[k++] = c->fpul;
    for (int i = 0; i < 16; i++) w[k++] = c->fr[i].u;
    for (int i = 0; i < 16; i++) w[k++] = c->xf[i].u;
    return k;
}

static void aica_snapshot(sh4_ctx *c, uint16_t *out) {
    aica_peek(1);   /* an observer: the AICA is not brought up to time by these reads */
    for (uint32_t o = 0; o < AICA_REGS; o += 2)
        out[o / 2] = (o >= 0x2808u && o < 0x2818u) ? 0
                   : (uint16_t)sh4_mmio_read(c, 0x00700000u + o, 2);
    aica_peek(0);
}

static void pvr_regs(uint32_t *out) {
    for (uint32_t i = 0; i < PVR_REGS; i++) out[i] = sh4rt_reg_get(0x005F8000u + 4 * i);
}

static void mmio_acc(void *u, uint32_t key, uint32_t val) {
    if (key >= 0x005F8000u && key < 0x005FA000u) return;   /* the pvr area */
    *(uint64_t *)u += mix64(((uint64_t)key << 32) | val);  /* order independent */
}

/* ---- ILLBLEED_HASH_DUMP ---- */
static const char *g_dump_dir;
static FILE *g_manifest;
static uint8_t *g_prev_ram;
static unsigned g_seq;

static void dump_file(const char *label, const char *ext, const void *p, size_t n) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s.%s", g_dump_dir, label, ext);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "[hash] cannot write %s\n", path); return; }
    fwrite(p, 1, n, f);
    fclose(f);
}

static void dump(sh4_ctx *c, const char *label, uint64_t v, const uint16_t *aica, const uint32_t *pvr) {
    char path[1200];
    if (!g_manifest) {
        hash_mkdir(g_dump_dir);
        snprintf(path, sizeof path, "%s/manifest.txt", g_dump_dir);
        g_manifest = fopen(path, "w");
        g_prev_ram = (uint8_t *)malloc(RAM_SIZE);
        if (!g_manifest || !g_prev_ram) { fprintf(stderr, "[hash] cannot write to %s\n", g_dump_dir); g_dump_dir = NULL; return; }
    }
    uint32_t w[80];
    int n = ctx_words(c, w);
    static const char *const names[] = {"sr", "gbr", "vbr", "ssr", "spc", "sgr", "dbr", "mach", "macl", "pr", "fpscr", "fpul"};
    snprintf(path, sizeof path, "%s/%s.regs", g_dump_dir, label);
    FILE *f = fopen(path, "w");
    if (f) {
        int k = 0;
        for (int i = 0; i < 16; i++) fprintf(f, "r%d=%08X\n", i, w[k++]);
        for (int i = 0; i < 8; i++) fprintf(f, "rb%d=%08X\n", i, w[k++]);
        for (int i = 0; i < 12; i++) fprintf(f, "%s=%08X\n", names[i], w[k++]);
        for (int i = 0; i < 16; i++) fprintf(f, "fr%d=%08X\n", i, w[k++]);
        for (int i = 0; i < 16; i++) fprintf(f, "xf%d=%08X\n", i, w[k++]);
        fprintf(f, "info_vblank=%llu\ninfo_cycles=%llu\n", (unsigned long long)v, (unsigned long long)c->cycles);
        fclose(f);
    }
    (void)n;
    /* RAM as oracle page deltas against the previous dump of this run */
    snprintf(path, sizeof path, "%s/%s.ram", g_dump_dir, label);
    f = fopen(path, "wb");
    if (f) {
        uint32_t hdr[3] = {0x4D41524Fu, 1, 0}, np = 0;
        fwrite(hdr, 4, 3, f);
        for (uint32_t p = 0; p < RAM_SIZE / PAGE; p++) {
            const uint8_t *cur = c->ram + p * PAGE;
            if (g_seq && !memcmp(cur, g_prev_ram + p * PAGE, PAGE)) continue;
            fwrite(&p, 4, 1, f);
            fwrite(cur, 1, PAGE, f);
            np++;
        }
        fseek(f, 8, SEEK_SET);
        fwrite(&np, 4, 1, f);
        fclose(f);
        memcpy(g_prev_ram, c->ram, RAM_SIZE);
    }
    dump_file(label, "vram", sh4rt_vram(), VRAM_SIZE);
    dump_file(label, "aram", sh4rt_aram(), ARAM_SIZE);
    dump_file(label, "aica", aica, AICA_REGS);
    dump_file(label, "pvr", pvr, PVR_REGS * 4);
    fprintf(g_manifest, "%u 00000000 %llu %s\n", g_seq++, (unsigned long long)v, label);
    fflush(g_manifest);
}

/* ---- the checkpoint ---- */
static int g_init;
static FILE *g_out;

static void statehash_init_once(void) {
    g_init = 1;
    const char *o = getenv("ILLBLEED_HASH_OUT");
    if (o && *o) {
        g_out = fopen(o, "a");
        if (!g_out) fprintf(stderr, "[hash] cannot append to %s\n", o);
    }
    g_dump_dir = getenv("ILLBLEED_HASH_DUMP");
    if (g_dump_dir && !*g_dump_dir) g_dump_dir = NULL;
}

void sh4rt_state_hash(sh4_ctx *c, const char *label, uint64_t vblank) {
    pvr_render_sync();   /* VRAM as the guest would see it */
    if (!g_init) statehash_init_once();
    static uint16_t aica[AICA_REGS / 2];
    static uint32_t pvr[PVR_REGS];
    uint32_t w[80];
    int nw = ctx_words(c, w);
    aica_snapshot(c, aica);
    pvr_regs(pvr);
    uint64_t mm = 0, fb;
    uint64_t vh = vram_hash(&fb);
    sh4rt_reg_foreach(mmio_acc, &mm);
    char line[512];
    snprintf(line, sizeof line,
             "[hash] %s v=%llu cyc=%llu ram=%016llX regs=%016llX vram=%016llX aram=%016llX "
             "aica=%016llX pvr=%016llX mmio=%016llX fb=%016llX\n",
             label, (unsigned long long)vblank, (unsigned long long)c->cycles,
             (unsigned long long)fnv64(FNV0, c->ram, RAM_SIZE),
             (unsigned long long)fnv64(FNV0, w, (size_t)nw * 4),
             (unsigned long long)vh,
             (unsigned long long)fnv64(FNV0, sh4rt_aram(), ARAM_SIZE),
             (unsigned long long)fnv64(FNV0, aica, sizeof aica),
             (unsigned long long)fnv64(FNV0, pvr, sizeof pvr), (unsigned long long)mm,
             (unsigned long long)fb);
    fputs(line, stderr);
    if (g_out) { fputs(line, g_out); fflush(g_out); }
    if (g_dump_dir) dump(c, label, vblank, aica, pvr);
}

/* ---- ILLBLEED_HASH_AT ---- */
#define MAX_RANGES 64
static struct { uint64_t lo, hi, step; } g_at[MAX_RANGES];
static int g_nat = -1;
static uint64_t g_last_v;
static int g_have_last;

static void parse_at(void) {
    g_nat = 0;
    const char *s = getenv("ILLBLEED_HASH_AT");
    while (s && *s && g_nat < MAX_RANGES) {
        char *end;
        uint64_t lo = strtoull(s, &end, 10), hi = lo, step = 1;
        if (end == s) { fprintf(stderr, "[hash] bad ILLBLEED_HASH_AT near '%s'\n", s); break; }
        s = end;
        if (*s == '-') { hi = strtoull(s + 1, &end, 10); s = end; }
        if (*s == '/') { step = strtoull(s + 1, &end, 10); s = end; if (!step) step = 1; }
        g_at[g_nat].lo = lo; g_at[g_nat].hi = hi; g_at[g_nat].step = step;
        g_nat++;
        if (*s == ',') s++;
        else if (*s) { fprintf(stderr, "[hash] bad ILLBLEED_HASH_AT near '%s'\n", s); break; }
    }
}

/* is some listed vblank in (a, b]? */
static int due(uint64_t a, uint64_t b, int open_start) {
    for (int i = 0; i < g_nat; i++) {
        uint64_t lo = g_at[i].lo, hi = g_at[i].hi, st = g_at[i].step;
        uint64_t from = open_start ? a + 1 : a;
        if (from < lo) from = lo;
        if (from > b || from > hi) continue;
        uint64_t k = from + (st - (from - lo) % st) % st;   /* first listed >= from */
        if (k <= b && k <= hi) return 1;
    }
    return 0;
}

void sh4rt_state_hash_poll(sh4_ctx *c, uint64_t vblank) {
    if (g_nat < 0) parse_at();
    if (!g_nat) return;
    int hit = g_have_last ? (vblank > g_last_v && due(g_last_v, vblank, 1)) : due(0, vblank, 0);
    if (!g_have_last || vblank > g_last_v) { g_last_v = vblank; g_have_last = 1; }
    if (!hit) return;
    char label[32];
    snprintf(label, sizeof label, "v%06llu", (unsigned long long)vblank);
    sh4rt_state_hash(c, label, vblank);
}
