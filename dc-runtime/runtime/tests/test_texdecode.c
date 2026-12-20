/* Texture decoder test: the render list's fast decoder (per-format loops,
 * palette and VQ codebook converted once, table twiddle) against the
 * per-texel reference decoder (pvr_rlist.c fetch()), texel for texel.
 *
 * Every format (ARGB1555, RGB565, ARGB4444, YUV422, bump, 4- and 8-bit
 * palette, reserved 7), twiddled / strided / non-strided, VQ, mipmaps, every
 * size, every palette RAM mode, on random VRAM and palettes, plus random
 * texture words with addresses anywhere in the 16 MiB the TCW can name (the
 * reference wraps at 8 MiB; the fast decoder hands those to it).  Also the
 * VRAM write generations (sh4rt.h) that let the render list reuse texture
 * hashes.
 *
 *   test_texdecode [cases] [seed]
 */
#include "sh4.h"
#include "sh4rt.h"
#include "pvr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_fail, g_pass;
#define CHECK(cond, ...) do { if (cond) g_pass++; else { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t regs[0x800];
#define REG(a) regs[((a) - 0x005F8000u) >> 2]
#define TEXT_CONTROL 0x005F80E4u
#define PAL_RAM_CTRL 0x005F8108u
#define PALETTE 0x005F9000u
#define VRAM_SIZE 0x800000u

static uint64_t g_rng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (uint32_t)(g_rng >> 16);
}

static uint8_t *g_vram;
static uint32_t *g_fast, *g_ref;
static uint64_t g_texels;
static uint32_t g_cover[8][2][2][2];   /* format, vq, twiddled, mip: cases compared */
static clock_t g_t_fast, g_t_ref;
static int g_max_log = 10;              /* sweep: largest log2 size (1024 in the first round) */

static void randomise(void) {
    for (uint32_t i = 0; i < VRAM_SIZE; i += 4) {
        uint32_t v = rnd();
        memcpy(g_vram + i, &v, 4);
    }
    for (uint32_t i = 0; i < 1024; i++) REG(PALETTE + 4 * i) = rnd() << 8 ^ rnd();
    REG(PAL_RAM_CTRL) = rnd() & 3;
    REG(TEXT_CONTROL) = rnd() & 31;
}

/* one texture: both decoders, compared */
static void one(uint32_t tsp, uint32_t tcw) {
    uint32_t n = pvr_texture_decode(tsp, tcw, regs, g_vram, NULL, 0);
    if (n > (1u << 21)) return;
    memset(g_fast, 0xA5, (size_t)n * 4);
    memset(g_ref, 0x5A, (size_t)n * 4);
    clock_t t0 = clock();
    pvr_texture_decode(tsp, tcw, regs, g_vram, g_fast, 0);
    clock_t t1 = clock();
    pvr_texture_decode(tsp, tcw, regs, g_vram, g_ref, 1);
    g_t_fast += t1 - t0;
    g_t_ref += clock() - t1;
    uint32_t bad = n;
    for (uint32_t i = 0; i < n; i++)
        if (g_fast[i] != g_ref[i]) { bad = i; break; }
    uint32_t fmt = (tcw >> 27) & 7, paletted = fmt == 5 || fmt == 6;
    uint32_t vq = (tcw >> 30) & 1, tw = paletted || !((tcw >> 26) & 1);
    if (!tw) vq = 0;
    uint32_t mip = (tcw >> 31) && tw && ((tsp >> 3) & 7) == (tsp & 7);
    g_cover[fmt][vq][tw][mip]++;
    g_texels += n;
    CHECK(bad == n, "tsp %02X tcw %08X (format %u vq %u twiddled %u mip %u, PAL_RAM_CTRL %u, stride %u): texel %u of %u "
          "fast %08X reference %08X", tsp & 0x3F, tcw, fmt, vq, tw, mip, REG(PAL_RAM_CTRL) & 3, REG(TEXT_CONTROL) & 31,
          bad, n, bad < n ? g_fast[bad] : 0, bad < n ? g_ref[bad] : 0);
}

/* every format x VQ x twiddle/stride x mip x size up to 256 (and the
 * square sizes up to 1024), at a random address that fits */
static void sweep(void) {
    for (uint32_t fmt = 0; fmt < 8; fmt++)
        for (uint32_t vq = 0; vq < 2; vq++)
            for (uint32_t mode = 0; mode < 3; mode++)   /* twiddled, non-twiddled, strided */
                for (uint32_t mip = 0; mip < 2; mip++)
                    for (uint32_t su = 0; su < 8; su++)
                        for (uint32_t sv = 0; sv < 8; sv++) {
                            if (((su > 5 || sv > 5) && su != sv) || su + 3 > (uint32_t)g_max_log || sv + 3 > (uint32_t)g_max_log) continue;
                            uint32_t addr = rnd() % (VRAM_SIZE - 0x300000u);
                            uint32_t tcw = mip << 31 | vq << 30 | fmt << 27 | (addr >> 3);
                            if (fmt == 5 || fmt == 6) tcw |= (rnd() & 0xFu) << 21 | (mode == 0 ? 0 : (rnd() & 0x30u) << 21);
                            else tcw |= (mode ? 1u << 26 : 0) | (mode == 2 ? 1u << 25 : 0);
                            one(su << 3 | sv, tcw);
                        }
}

/* random texture words anywhere (addresses up to 16 MiB, near the end of VRAM) */
static void random_cases(int cases) {
    for (int i = 0; i < cases; i++) {
        uint32_t su = rnd() % 8, sv = rnd() & 1 ? su : rnd() % 8;
        if (su + sv > 12) { su = rnd() % 7; sv = rnd() % 7; }
        uint32_t tcw = rnd() << 16 ^ rnd();
        uint32_t k = rnd() % 10;
        if (k < 3) tcw = (tcw & ~0x1FFFFFu) | ((VRAM_SIZE - 1 - rnd() % 0x40000u) >> 3);   /* runs past the end */
        else if (k < 8) tcw = (tcw & ~0x1FFFFFu) | ((rnd() % VRAM_SIZE) >> 3);
        one(su << 3 | sv, tcw);
    }
}

static void test_generations(void) {
    uint64_t s0 = sh4rt_vram_seq();
    CHECK(sh4rt_vram_range_seq(0x100000, 0x101000) <= s0, "range stamp not newer than the counter");
    sh4rt_vram_touch(0x100FFF, 2);   /* two pages */
    uint64_t s1 = sh4rt_vram_seq();
    CHECK(s1 > s0 && sh4rt_vram_range_seq(0x100000, 0x101000) == s1 && sh4rt_vram_range_seq(0x101000, 0x102000) == s1 &&
          sh4rt_vram_range_seq(0x102000, 0x103000) < s1, "64-bit-path touch stamps exactly its pages");
    sh4rt_vram_touch(VRAM_SIZE - 1, 2);   /* wraps */
    uint64_t s2 = sh4rt_vram_seq();
    CHECK(sh4rt_vram_range_seq(VRAM_SIZE - 0x1000, VRAM_SIZE) == s2 && sh4rt_vram_range_seq(0, 0x1000) == s2,
          "touch wraps at 8 MiB");
    /* 32-bit path: a32 0x400100 (bank 1) -> 64-bit 0x000204 */
    sh4rt_vram_touch32(0x400100, 4);
    uint64_t s3 = sh4rt_vram_seq();
    CHECK(sh4rt_vram_range_seq(0x0, 0x1000) == s3 && sh4rt_vram_range_seq(0x1000, 0x2000) < s3, "32-bit-path touch");
    /* a CPU store through the 32-bit path (0xA5xxxxxx) and the 64-bit path */
    sh4_ctx c;
    memset(&c, 0, sizeof c);
    sh4_mmio_write(&c, 0xA5200000u, 0x12345678u, 4);   /* a32 0x200000 -> 0x400000 */
    uint64_t s4 = sh4rt_vram_seq();
    CHECK(s4 > s3 && sh4rt_vram_range_seq(0x400000, 0x401000) == s4, "32-bit-path store stamps its page");
    sh4_mmio_write(&c, 0xA4345678u & ~1u, 0xBEEF, 2);
    uint64_t s5 = sh4rt_vram_seq();
    CHECK(s5 > s4 && sh4rt_vram_range_seq(0x345000, 0x346000) == s5, "64-bit-path store stamps its page");
    sh4rt_vram_touch_all();
    uint64_t s6 = sh4rt_vram_seq();
    CHECK(sh4rt_vram_range_seq(0x7FF000, 0x800000) == s6 && sh4rt_vram_range_seq(0x3000, 0x4000) == s6, "touch all");
}

/* test_texdecode bench: ns per texel of each kind, 256x256 (mipmapped where possible) */
static void bench(void) {
    randomise();
    static const struct { const char *name; uint32_t tcw; } k[] = {
        {"1555 twiddled", 0u << 27}, {"565 twiddled", 1u << 27}, {"4444 twiddled mip", 1u << 31 | 2u << 27},
        {"565 strided", 1u << 27 | 1u << 26}, {"YUV twiddled", 3u << 27}, {"YUV strided", 3u << 27 | 1u << 26},
        {"pal4", 5u << 27}, {"pal8 mip", 1u << 31 | 6u << 27}, {"VQ 565", 1u << 30 | 1u << 27},
        {"VQ 1555 mip", 1u << 31 | 1u << 30}};
    for (int ref = 0; ref < 2; ref++)
        for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
            uint32_t tsp = 5u << 3 | 5u, tcw = k[i].tcw | (0x100000u >> 3);
            uint32_t n = pvr_texture_decode(tsp, tcw, regs, g_vram, NULL, 0);
            clock_t t0 = clock();
            int reps = ref ? 20 : 200;
            for (int r = 0; r < reps; r++) pvr_texture_decode(tsp, tcw, regs, g_vram, g_fast, ref);
            double ns = 1e9 * (double)(clock() - t0) / CLOCKS_PER_SEC / reps / n;
            printf("%-10s %-18s %6.2f ns/texel\n", ref ? "reference" : "fast", k[i].name, ns);
        }
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "bench")) {
        static sh4_ctx bctx;
        if (sh4_mem_init(&bctx) != 0) return 1;
        g_vram = sh4rt_vram();
        g_fast = (uint32_t *)malloc((size_t)4 << 21);
        if (!g_fast) return 1;
        bench();
        return 0;
    }
    int cases = argc > 1 ? atoi(argv[1]) : 4000;
    if (argc > 2) g_rng ^= (uint64_t)strtoull(argv[2], NULL, 0) * 0xD1B54A32D192ED03ull;
    static sh4_ctx ctx;
    if (sh4_mem_init(&ctx) != 0) return 1;
    g_vram = sh4rt_vram();
    g_fast = (uint32_t *)malloc((size_t)4 << 21);
    g_ref = (uint32_t *)malloc((size_t)4 << 21);
    if (!g_fast || !g_ref) return 1;
    test_generations();
    for (int round = 0; round < 3; round++) {
        g_max_log = round ? 8 : 10;
        randomise();
        sweep();
        random_cases(cases / 3);
    }
    /* palette RAM modes on a fixed set of paletted textures */
    for (uint32_t m = 0; m < 4; m++) {
        REG(PAL_RAM_CTRL) = m;
        for (uint32_t f = 5; f <= 6; f++)
            for (uint32_t vq = 0; vq < 2; vq++) one(3u << 3 | 3u, vq << 30 | f << 27 | (0x123458u >> 3) | 0x5u << 21);
    }
    uint32_t missing = 0;
    for (int f = 0; f < 8; f++)
        for (int vq = 0; vq < 2; vq++)
            for (int tw = 0; tw < 2; tw++)
                for (int mip = 0; mip < 2; mip++) {
                    int possible = !(vq && !tw) && !(mip && !tw) && !(!tw && (f == 5 || f == 6));
                    if (possible && !g_cover[f][vq][tw][mip]) {
                        printf("not covered: format %d vq %d twiddled %d mip %d\n", f, vq, tw, mip);
                        missing++;
                    }
                }
    CHECK(missing == 0, "every format / VQ / twiddle / mip combination compared");
    printf("test_texdecode: %d passed, %d failed (%llu texels compared; decode time fast %.0f ms, reference %.0f ms)\n",
           g_pass, g_fail, (unsigned long long)g_texels, 1000.0 * g_t_fast / CLOCKS_PER_SEC, 1000.0 * g_t_ref / CLOCKS_PER_SEC);
    return g_fail ? 1 : 0;
}
