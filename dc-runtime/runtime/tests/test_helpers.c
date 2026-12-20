/* Self-test for the SH-4 runtime helpers.  Links helpers.c + memory.c only
 * (no generated code, no dispatch table). */
#include "sh4.h"
#include "sh4rt.h"
#include "sh4_fpu_fast.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <xmmintrin.h>
#include "sh4rt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int g_fail, g_pass;

#define CHECK(cond) do { \
    if (cond) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

#define CHECK_EQ(a, b) do { \
    uint64_t a_ = (uint64_t)(a), b_ = (uint64_t)(b); \
    if (a_ == b_) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s == 0x%llX, expected 0x%llX\n", \
                             __FILE__, __LINE__, #a, (unsigned long long)a_, \
                             (unsigned long long)b_); } \
} while (0)

/* ---- tiny models of the other instructions used in the manual's sequences ---- */
static void div0u(sh4_ctx *c) { c->m = c->q = c->t = 0; }
static void div0s(sh4_ctx *c, int m, int n) {
    c->q = c->r[n] >> 31;
    c->m = c->r[m] >> 31;
    c->t = c->q != c->m;
}
static void rotcl(sh4_ctx *c, int n) {
    uint32_t t = c->r[n] >> 31;
    c->r[n] = (c->r[n] << 1) | c->t;
    c->t = t;
}
static void subc(sh4_ctx *c, int m, int n) {
    uint32_t tmp1 = c->r[n] - c->r[m];
    uint32_t tmp0 = c->r[n];
    c->r[n] = tmp1 - c->t;
    c->t = (tmp0 < tmp1) || (tmp1 < c->r[n]);
}
static void addc(sh4_ctx *c, int m, int n) {
    uint32_t tmp1 = c->r[n] + c->r[m];
    uint32_t tmp0 = c->r[n];
    c->r[n] = tmp1 + c->t;
    c->t = (tmp0 > tmp1) || (tmp1 > c->r[n]);
}
static uint32_t exts_w(uint32_t v) { return (uint32_t)(int32_t)(int16_t)v; }

/* Manual: "R1 (32 bits) / R0 (16 bits) = R1 (16 bits): unsigned"
 *   SHLL16 R0 ; DIV0U ; .arepeat 16 DIV1 R0,R1 ; ROTCL R1 ; EXTU.W R1,R1 */
static uint32_t div_u32_16(sh4_ctx *c, uint32_t dividend, uint32_t divisor) {
    c->r[0] = divisor << 16;
    c->r[1] = dividend;
    div0u(c);
    for (int i = 0; i < 16; i++) sh4_div1(c, 1, 0);
    rotcl(c, 1);
    return c->r[1] & 0xFFFF;
}

/* Manual: "R1:R2 (64 bits) / R0 (32 bits) = R2 (32 bits): unsigned"
 *   DIV0U ; .arepeat 32 { ROTCL R2 ; DIV1 R0,R1 } ; ROTCL R2 */
static uint32_t div_u64_32(sh4_ctx *c, uint64_t dividend, uint32_t divisor) {
    c->r[0] = divisor;
    c->r[1] = (uint32_t)(dividend >> 32);
    c->r[2] = (uint32_t)dividend;
    div0u(c);
    for (int i = 0; i < 32; i++) { rotcl(c, 2); sh4_div1(c, 1, 0); }
    rotcl(c, 2);
    return c->r[2];
}

/* Manual: "R1 (16 bits) / R0 (16 bits) = R1 (16 bits): signed"
 *   SHLL16 R0 ; EXTS.W R1,R1 ; XOR R2,R2 ; MOV R1,R3 ; ROTCL R3 ; SUBC R2,R1 ;
 *   DIV0S R0,R1 ; .arepeat 16 DIV1 R0,R1 ; EXTS.W R1,R1 ; ROTCL R1 ;
 *   ADDC R2,R1 ; EXTS.W R1,R1 */
static int32_t div_s16_16(sh4_ctx *c, int16_t dividend, int16_t divisor) {
    c->r[0] = (uint32_t)(int32_t)divisor << 16;
    c->r[1] = exts_w((uint32_t)(int32_t)dividend);
    c->r[2] = 0;
    c->r[3] = c->r[1];
    rotcl(c, 3);
    subc(c, 2, 1);
    div0s(c, 0, 1);
    for (int i = 0; i < 16; i++) sh4_div1(c, 1, 0);
    c->r[1] = exts_w(c->r[1]);
    rotcl(c, 1);
    addc(c, 2, 1);
    return (int32_t)exts_w(c->r[1]);
}

static void test_div1(sh4_ctx *c) {
    static const uint32_t u[][2] = {
        {100, 7}, {0x12345678, 0x1235}, {0xFFFEFFFF, 0xFFFF}, {0, 1}, {65535, 1},
        {0x7FFF0000, 0x8000}, {1000000, 999}, {0x0000FFFF, 0x0100},
    };
    for (size_t i = 0; i < sizeof u / sizeof u[0]; i++) {
        uint32_t q = div_u32_16(c, u[i][0], u[i][1]);
        CHECK_EQ(q, u[i][0] / u[i][1]);
    }
    static const struct { uint64_t n; uint32_t d; } w[] = {
        {0x0000000123456789ull, 0x10000}, {0x00000000FFFFFFFFull, 3},
        {0x7FFFFFFF00000000ull, 0x80000000u}, {0x12345678ABCDEF01ull, 0x9ABCDEF0u},
        {0xFFFFFFFE00000001ull, 0xFFFFFFFFu},
    };
    for (size_t i = 0; i < sizeof w / sizeof w[0]; i++) {
        uint32_t q = div_u64_32(c, w[i].n, w[i].d);
        CHECK_EQ(q, (uint32_t)(w[i].n / w[i].d));
    }
    static const int16_t s[][2] = {
        {100, 7}, {-100, 7}, {100, -7}, {-100, -7}, {32767, 1}, {-32767, 1},
        {-32768, 2}, {0, -5}, {-1, 1}, {1, -1}, {12345, -123}, {-30000, 300}, {7, 100},
        {-7, 100},
    };
    for (size_t i = 0; i < sizeof s / sizeof s[0]; i++) {
        int32_t q = div_s16_16(c, s[i][0], s[i][1]);
        int32_t expect = (int32_t)s[i][0] / (int32_t)s[i][1];
        if (q != expect)
            fprintf(stderr, "  signed %d / %d = %d (expected %d)\n", s[i][0], s[i][1], q, expect);
        CHECK_EQ((uint32_t)q, (uint32_t)expect);
    }
}

/* sh4_divu_chain (the translator's fused DIV0U + k x (ROTCL Rq ; DIV1 Rd,Rr))
 * against the steps: every register and T/Q/M, random and edge operands,
 * k = 1..32, also Rr >= Rd (then it must refuse and change nothing) */
static uint64_t divu_rng = 0x9E3779B97F4A7C15ull;
static uint32_t divu_rand(void) {
    divu_rng ^= divu_rng << 13; divu_rng ^= divu_rng >> 7; divu_rng ^= divu_rng << 17;
    return (uint32_t)(divu_rng >> 16);
}
static uint32_t divu_pick(void) {
    static const uint32_t edge[] = {0, 1, 2, 3, 0x7FFFFFFFu, 0x80000000u, 0x80000001u, 0xFFFFFFFEu, 0xFFFFFFFFu,
                                    0xFFFFu, 0x10000u, 0x12345678u};
    uint32_t s = divu_rand() & 15u, v = divu_rand();
    if (s < 3) return edge[divu_rand() % (sizeof edge / sizeof edge[0])];
    if (s < 6) return v >> (divu_rand() & 31u);   /* small values */
    return v;
}
static void test_divu_chain(void) {
    long bad = 0, fused = 0, refused = 0;
    for (long n = 0; n < 4000000; n++) {
        sh4_ctx a, b;
        memset(&a, 0, sizeof a);
        for (int i = 0; i < 16; i++) a.r[i] = divu_rand();
        int q = 1, d = 0, r = 2;
        if (n & 1) { q = 2; d = 4; r = 3; }   /* _modlu's registers */
        int k = (n % 5 == 0) ? 1 + (int)(divu_rand() % 32u) : 32;
        a.r[d] = divu_pick();
        a.r[q] = divu_pick();
        uint32_t rr = divu_pick();
        if ((n & 3) != 3 && a.r[d]) rr %= a.r[d];   /* mostly Rr < Rd: the fused case */
        a.r[r] = rr;
        a.t = a.q = a.m = 0;   /* DIV0U */
        b = a;
        int ok = sh4_divu_chain(&a, q, d, r, k);
        if (ok) fused++;
        else {
            refused++;
            if (memcmp(&a, &b, sizeof a) != 0) bad++;   /* refused: unchanged */
            continue;
        }
        for (int i = 0; i < k; i++) { rotcl(&b, q); sh4_div1(&b, r, d); }
        if (memcmp(a.r, b.r, sizeof a.r) != 0 || a.t != b.t || a.q != b.q || a.m != b.m) {
            if (bad++ < 5)
                fprintf(stderr, "  divu chain k=%d: q %08X/%08X r %08X/%08X t%u/%u q%u/%u\n", k, a.r[q], b.r[q],
                        a.r[r], b.r[r], a.t, b.t, a.q, b.q);
        }
    }
    printf("divu chain: %ld fused, %ld refused, %ld wrong\n", fused, refused, bad);
    CHECK(bad == 0);
    CHECK(fused > 2000000 && refused > 100000);
}

static void test_shifts(void) {
    CHECK_EQ(sh4_shad(1, 31), 0x80000000u);
    CHECK_EQ(sh4_shad(1, 32), 1u);                         /* only low 5 bits used */
    CHECK_EQ(sh4_shad(0x80000000u, (uint32_t)-1), 0xC0000000u);
    CHECK_EQ(sh4_shad(0x80000000u, (uint32_t)-31), 0xFFFFFFFFu);
    CHECK_EQ(sh4_shad(0x80000000u, (uint32_t)-32), 0xFFFFFFFFu); /* Rm&0x1F==0, negative */
    CHECK_EQ(sh4_shad(0x40000000u, (uint32_t)-32), 0u);
    CHECK_EQ(sh4_shad(0x40000000u, (uint32_t)-30), 1u);
    CHECK_EQ(sh4_shad(0x12345678u, 0x80000000u), 0u);      /* -2^31: &0x1F == 0 -> sign */
    CHECK_EQ(sh4_shld(0x80000000u, (uint32_t)-1), 0x40000000u);
    CHECK_EQ(sh4_shld(0x80000000u, (uint32_t)-31), 1u);
    CHECK_EQ(sh4_shld(0x80000000u, (uint32_t)-32), 0u);
    CHECK_EQ(sh4_shld(0xFFFFFFFFu, 4), 0xFFFFFFF0u);
    CHECK_EQ(sh4_shld(0xFFFFFFFFu, 0), 0xFFFFFFFFu);
}

static void put16(sh4_ctx *c, uint32_t a, uint16_t v) { sh4_write16(c, a, v); }

static void test_mac(sh4_ctx *c) {
    const uint32_t A = 0x8C100000u, B = 0x8C100100u;
    /* MAC.W, S=1: positive saturation */
    put16(c, A, 0x7FFF); put16(c, B, 0x7FFF);
    c->r[4] = A; c->r[5] = B; c->s = 1; c->mach = 0x12345678u; c->macl = 0x7FFFFFF0u;
    sh4_mac_w(c, 4, 5);
    CHECK_EQ(c->macl, 0x7FFFFFFFu);
    CHECK_EQ(c->mach, 0x12345678u);  /* untouched in saturation mode */
    CHECK_EQ(c->r[4], A + 2); CHECK_EQ(c->r[5], B + 2);
    /* MAC.W, S=1: negative saturation */
    put16(c, A, 0x7FFF); put16(c, B, 0x8000);
    c->r[4] = A; c->r[5] = B; c->macl = 0x80000010u;
    sh4_mac_w(c, 4, 5);
    CHECK_EQ(c->macl, 0x80000000u);
    /* MAC.W, S=1: no overflow -> plain add */
    put16(c, A, (uint16_t)-3); put16(c, B, 5);
    c->r[4] = A; c->r[5] = B; c->macl = 10;
    sh4_mac_w(c, 4, 5);
    CHECK_EQ(c->macl, (uint32_t)-5);
    /* MAC.W, S=0: 64-bit accumulate with borrow into MACH */
    put16(c, A, (uint16_t)-2); put16(c, B, 3);
    c->r[4] = A; c->r[5] = B; c->s = 0; c->mach = 0; c->macl = 1;
    sh4_mac_w(c, 4, 5);
    CHECK_EQ(c->mach, 0xFFFFFFFFu); CHECK_EQ(c->macl, 0xFFFFFFFBu);
    /* MAC.W @R4+,@R4+: two consecutive words, R4 += 4 */
    put16(c, A, 3); put16(c, A + 2, 4);
    c->r[4] = A; c->mach = 0; c->macl = 0;
    sh4_mac_w(c, 4, 4);
    CHECK_EQ(c->macl, 12u); CHECK_EQ(c->r[4], A + 4);

    /* MAC.L, S=0 */
    sh4_write32(c, A, 0x40000000u); sh4_write32(c, B, 0x40000000u);
    c->r[4] = A; c->r[5] = B; c->mach = 0; c->macl = 0;
    sh4_mac_l(c, 4, 5);
    CHECK_EQ(c->mach, 0x10000000u); CHECK_EQ(c->macl, 0u);
    CHECK_EQ(c->r[4], A + 4); CHECK_EQ(c->r[5], B + 4);
    /* MAC.L, S=1: positive 48-bit saturation */
    c->r[4] = A; c->r[5] = B; c->s = 1; c->mach = 0; c->macl = 0;
    sh4_mac_l(c, 4, 5);
    CHECK_EQ(c->mach, 0x00007FFFu); CHECK_EQ(c->macl, 0xFFFFFFFFu);
    /* MAC.L, S=1: negative saturation */
    sh4_write32(c, B, 0xC0000000u);
    c->r[4] = A; c->r[5] = B; c->mach = 0; c->macl = 0;
    sh4_mac_l(c, 4, 5);
    CHECK_EQ(c->mach, 0xFFFF8000u); CHECK_EQ(c->macl, 0u);
    /* MAC.L, S=1: in range (negative accumulator + positive product) */
    sh4_write32(c, A, 1000); sh4_write32(c, B, 3);
    c->r[4] = A; c->r[5] = B; c->mach = 0xFFFFFFFFu; c->macl = 0xFFFFFFFFu; /* -1 */
    sh4_mac_l(c, 4, 5);
    CHECK_EQ(c->mach, 0u); CHECK_EQ(c->macl, 2999u);
    c->s = 0;
}

static void test_fsca(sh4_ctx *c) {
    c->fpul = 0;
    sh4_fsca(c, 0);
    CHECK(c->fr[0].f == 0.0f && c->fr[1].f == 1.0f);
    c->fpul = 0x4000;
    sh4_fsca(c, 2);
    CHECK(c->fr[2].f == 1.0f && c->fr[3].f == 0.0f);
    c->fpul = 0x12348000u;   /* only low 16 bits count */
    sh4_fsca(c, 4);
    CHECK(c->fr[4].f == 0.0f && c->fr[5].f == -1.0f);
    c->fpul = 0xC000;
    sh4_fsca(c, 6);
    CHECK(c->fr[6].f == -1.0f && c->fr[7].f == 0.0f);
    c->fpul = 0x2000;
    sh4_fsca(c, 8);
    CHECK(fabsf(c->fr[8].f - 0.70710678f) < 1e-6f && fabsf(c->fr[9].f - 0.70710678f) < 1e-6f);
    c->fpul = 0xE000;        /* -45 degrees */
    sh4_fsca(c, 10);
    CHECK(fabsf(c->fr[10].f + 0.70710678f) < 1e-6f && fabsf(c->fr[11].f - 0.70710678f) < 1e-6f);
}

static void test_banks(sh4_ctx *c) {
    /* SR: MD=1,RB=1 -> MD=1,RB=0 swaps; MD=0 (user) always bank 0 */
    c->sr_rest = 0x700000F0u;
    c->t = c->s = c->q = c->m = 0;
    for (int i = 0; i < 8; i++) { c->r[i] = 0x100 + i; c->rbank[i] = 0x200 + i; }
    sh4_set_sr(c, 0x500000F1u | SR_M | SR_Q | SR_S);  /* RB -> 0 */
    CHECK_EQ(c->r[0], 0x200u); CHECK_EQ(c->rbank[7], 0x107u);
    CHECK_EQ(c->t, 1u); CHECK_EQ(c->s, 1u); CHECK_EQ(c->q, 1u); CHECK_EQ(c->m, 1u);
    CHECK_EQ(sh4_get_sr(c), 0x500003F3u);
    sh4_set_sr(c, 0x200000F0u);                         /* MD=0, RB=1: still bank 0 */
    CHECK_EQ(c->r[0], 0x200u);
    sh4_set_sr(c, 0x600000F0u);                         /* MD=1, RB=1: bank 1 */
    CHECK_EQ(c->r[0], 0x100u);
    CHECK_EQ(c->t, 0u);

    /* FPSCR.FR swap and FRCHG */
    c->fpscr = 0;
    for (int i = 0; i < 16; i++) { c->fr[i].u = i; c->xf[i].u = 0x100 + i; }
    sh4_set_fpscr(c, FPSCR_FR | 1u);
    CHECK_EQ(c->fr[3].u, 0x103u); CHECK_EQ(c->xf[3].u, 3u);
    sh4_set_fpscr(c, FPSCR_FR);                          /* no FR change: no swap */
    CHECK_EQ(c->fr[3].u, 0x103u);
    sh4_frchg(c);
    CHECK_EQ(c->fr[3].u, 3u); CHECK_EQ(c->fpscr & FPSCR_FR, 0u);
}

static void test_sq(sh4_ctx *c) {
    /* QACR0 = area 3 (bits 4:2 = 3) -> SQ0 flush lands in main RAM */
    sh4_mmio_write(c, 0xFF000038u, 3u << 2, 4);
    for (uint32_t i = 0; i < 8; i++) sh4_write32(c, 0xE0000000u + 4 * i, 0xA0A00000u + i);
    sh4_pref(c, 0xE0123440u);   /* SQ0, target 0x0C123440 */
    CHECK_EQ(sh4_read32(c, 0x8C123440u), 0xA0A00000u);
    CHECK_EQ(sh4_read32(c, 0x8C12345Cu), 0xA0A00007u);
    /* polled register reads back the last write; byte lanes merge */
    sh4_write32(c, 0xA05F6900u, 0x11223344u);
    sh4_write8(c, 0xA05F6901u, 0xAB);
    CHECK_EQ(sh4_read32(c, 0xA05F6900u), 0x1122AB44u);
    CHECK_EQ(sh4_read16(c, 0x005F6902u), 0x1122u);       /* P0 alias, same register */
    /* VRAM 32-bit path interleave: 0xA5000004 is 64-bit offset 8, 0xA5400000 offset 4 */
    sh4_write32(c, 0xA5000004u, 0xCAFEBABEu);
    sh4_write32(c, 0xA5400000u, 0xDEADBEEFu);
    CHECK_EQ(sh4_read32(c, 0xA4000008u), 0xCAFEBABEu);
    CHECK_EQ(sh4_read32(c, 0xA4000004u), 0xDEADBEEFu);
}

/* FPSCR.DN / RM on the host FPU, including on a new Windows fiber, which
 * starts in the host default mode until the runtime resyncs it. */
static float fp_add(float a, float b) { volatile float x = a, y = b; return x + y; }
static float fp_mul(float a, float b) { volatile float x = a, y = b; return x * y; }
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static void check_guest_fp(void) {
    const float tiny = 1.17549435e-38f;                       /* FLT_MIN */
    /* DN=1: a denormal result flushes to (signed) zero ... */
    CHECK_EQ(fbits(fp_mul(tiny, 0.5f)), 0x00000000u);
    CHECK_EQ(fbits(fp_mul(-tiny, 0.5f)), 0x80000000u);
    /* ... and a denormal input counts as zero (0x00000001 + 0 = 0) */
    float den; uint32_t one = 1; memcpy(&den, &one, 4);
    CHECK_EQ(fbits(fp_add(den, 0.0f)), 0x00000000u);
    /* RM=1: 1/3 rounds toward zero (0x3EAAAAAA; nearest gives ...AB) */
    volatile float three = 3.0f;
    CHECK_EQ(fbits(1.0f / three), 0x3EAAAAAAu);
}

static sh4_ctx *g_fc;
static void *g_main_fiber;
static void WINAPI fp_fiber(void *p) {
    (void)p;
    sh4rt_fp_resync(g_fc);   /* what fiber.c does at every fiber start */
    check_guest_fp();
    SwitchToFiber(g_main_fiber);
}

static void test_fp_modes(sh4_ctx *c) {
    sh4_set_fpscr(c, 0x00040001u);   /* DN=1, round to zero (the BIOS value; the game runs with RM=0) */
    check_guest_fp();
    /* DN=0, RM=0: denormals survive, 1/3 rounds to nearest */
    sh4_set_fpscr(c, 0x00000000u);
    CHECK_EQ(fbits(fp_mul(1.17549435e-38f, 0.5f)), 0x00400000u);
    volatile float three = 3.0f;
    CHECK_EQ(fbits(1.0f / three), 0x3EAAAAABu);
    sh4_set_fpscr(c, 0x00040001u);
    /* a new fiber, resynced */
    g_fc = c;
    g_main_fiber = ConvertThreadToFiber(NULL);
    void *f = CreateFiberEx(64 << 10, 1 << 20, 0, fp_fiber, NULL);
    CHECK(f != NULL);
    if (f) { SwitchToFiber(f); DeleteFiber(f); }
    /* host code clobbering the mode is caught by sh4rt_fp_check */
    _mm_setcsr(0x1F80u);
    sh4rt_fp_check(c);
    check_guest_fp();
    CHECK(sh4rt_fp_clobbers() >= 1);
}

/* ---- FPU against real hardware: probe disc 2 pages 2-4 ----
 * Inputs from tools/dc_timing_probe/probe2_gen.py (fpu_cases, FSCA_ANGLES,
 * FSRRA_INPUTS); results transcribed from the console
 * (tools/dc_timing_probe/results/hw2_2026-12-06_vga.txt).  FPSCR as on the
 * disc: DN=1, RM = the row's mode. */
static float fu(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

static const struct { int rz; uint32_t a[4], b[4], hw; } k_fipr[] = {
    {0, {0x3F800000, 0x33800000, 0x33800000, 0x00000000}, {0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000}, 0x3F800001},
    {1, {0x3F800000, 0x33800000, 0x33800000, 0x00000000}, {0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000}, 0x3F800001},
    {0, {0x4B800000, 0x3F800000, 0xCB800000, 0x00000000}, {0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000}, 0x3F800000},
    {1, {0x4B800000, 0x3F800000, 0xCB800000, 0x00000000}, {0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000}, 0x3F800000},
    {0, {0x3F800000, 0x33800000, 0x33800000, 0x33800000}, {0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000}, 0x3F800002},
    {1, {0x3F800000, 0x33800000, 0x33800000, 0x33800000}, {0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000}, 0x3F800001},
    {0, {0x3F83FFFC, 0x41004000, 0x3E000000, 0xBF800000}, {0x3E007DFC, 0x41000000, 0xC0080080, 0x427FFF40}, 0xBC2BF400},
    {1, {0x3F83FFFC, 0x41004000, 0x3E000000, 0xBF800000}, {0x3E007DFC, 0x41000000, 0xC0080080, 0x427FFF40}, 0xBC2BF400},
    {0, {0x40808000, 0x40000000, 0xC07FFD00, 0x3D79E000}, {0xC17FFF80, 0xBE000000, 0xBE7E0080, 0x41800004}, 0xC27A200A},
    {1, {0x40808000, 0x40000000, 0xC07FFD00, 0x3D79E000}, {0xC17FFF80, 0xBE000000, 0xBE7E0080, 0x41800004}, 0xC27A2009},
};
/* FTRV XMTRX,FV0: XF[i + 4j] = M[i][j], vector v; hardware FR0-FR3 in RN then RZ */
static const uint32_t k_xmtrx[16] = {
    0x3F800000, 0x4B800000, 0x3F800000, 0xC2000000, 0x33800000, 0x3F800000, 0x33800000, 0xBCFFFFFF,
    0x33800000, 0xCB800000, 0x33800000, 0x41FFEF01, 0x00000000, 0x00000000, 0x33800000, 0x3D800000,
};
static const uint32_t k_ftrv_v[4] = {0x3F800800, 0x3F801000, 0x3F800000, 0x3F800000};
static const uint32_t k_ftrv_hw[2][4] = {
    {0x3F800801, 0x45800800, 0x3F800802, 0x3C77CA00},
    {0x3F800801, 0x45800800, 0x3F800801, 0x3C77CA00},
};
/* FMAC: FR0 * FRm + FRn */
static const struct { int rz; uint32_t a, b, d, hw; } k_fmac[] = {
    {0, 0x3F800800, 0x3F800800, 0xBF801000, 0x33800000}, {1, 0x3F800800, 0x3F800800, 0xBF801000, 0x33800000},
    {0, 0x3F800001, 0x3F7FFFFF, 0xBF800000, 0x337FFFFE}, {1, 0x3F800001, 0x3F7FFFFF, 0xBF800000, 0x337FFFFE},
    {0, 0x40400000, 0x3F800003, 0xC0400000, 0x35900000}, {1, 0x40400000, 0x3F800003, 0xC0400000, 0x35900000},
};
/* FSRRA (RN); 0.001 and 1e6 are 1 ulp off the correctly rounded value on hardware */
static const struct { uint32_t x, hw; int known_diff; } k_fsrra[] = {
    {0x3F800000, 0x3F800000, 0}, {0x40000000, 0x3F3504F3, 0}, {0x40400000, 0x3F13CD3A, 0},
    {0x40800000, 0x3F000000, 0}, {0x3F000000, 0x3FB504F3, 0}, {0x41200000, 0x3EA1E89B, 0},
    {0x3F400000, 0x3F93CD3A, 0}, {0x3FC00000, 0x3F5105EC, 0}, {0x40E00000, 0x3EC1848F, 0},
    {0x3A83126F, 0x41FCFB73, 0}, {0x49742400, 0x3A83126E, 0}, {0x4640E6B6, 0x3C1374BD, 0},
};
/* FSCA (RN): hardware sin, cos; known_diff bit 0 = sin, bit 1 = cos expected to
 * differ from ours (none since the hardware model) */
static const struct { uint32_t a, s, co; int known_diff; } k_fsca[] = {
    {0x00000, 0x00000000, 0x3F800000, 0}, {0x00001, 0x38C91000, 0x3F800000, 0},
    {0x00100, 0x3CC90AB0, 0x3F7FEC44, 0}, {0x01000, 0x3EC3EF15, 0x3F6C835E, 0},
    {0x02000, 0x3F3504F3, 0x3F3504F3, 0}, {0x02AAB, 0x3F5DB4E4, 0x3EFFFC60, 0},
    {0x04000, 0x3F800000, 0x00000000, 0}, {0x05555, 0x3F5DB4E4, 0xBEFFFC60, 0},
    {0x08000, 0x00000000, 0xBF800000, 0}, {0x0C000, 0xBF800000, 0x00000000, 0},
    {0x0E38E, 0xBF248ECC, 0x3F441A97, 0}, {0x10001, 0x38C91000, 0x3F800000, 0},
};

static void test_fpu_hardware(sh4_ctx *c) {
    int rows = 0, ok = 0;
    for (size_t i = 0; i < sizeof k_fipr / sizeof k_fipr[0]; i++) {
        sh4_set_fpscr(c, 0x00040000u | (uint32_t)k_fipr[i].rz);
        for (int k = 0; k < 4; k++) { c->fr[k].u = k_fipr[i].a[k]; c->fr[4 + k].u = k_fipr[i].b[k]; }
        sh4_fipr(c, 4, 0);                           /* FIPR FV0,FV4 -> FR7 */
        rows++; ok += c->fr[7].u == k_fipr[i].hw;
        CHECK_EQ(c->fr[7].u, k_fipr[i].hw);
    }
    for (int rz = 0; rz < 2; rz++) {
        sh4_set_fpscr(c, 0x00040000u | (uint32_t)rz);
        for (int k = 0; k < 16; k++) c->xf[k].u = k_xmtrx[k];
        for (int k = 0; k < 4; k++) c->fr[8 + k].u = k_ftrv_v[k];
        sh4_ftrv(c, 8);
        for (int k = 0; k < 4; k++) {
            rows++; ok += c->fr[8 + k].u == k_ftrv_hw[rz][k];
            CHECK_EQ(c->fr[8 + k].u, k_ftrv_hw[rz][k]);
        }
    }
    for (size_t i = 0; i < sizeof k_fmac / sizeof k_fmac[0]; i++) {
        sh4_set_fpscr(c, 0x00040000u | (uint32_t)k_fmac[i].rz);
        float r = sh4_fmac(c, fu(k_fmac[i].a), fu(k_fmac[i].b), fu(k_fmac[i].d));
        rows++; ok += fbits(r) == k_fmac[i].hw;
        CHECK_EQ(fbits(r), k_fmac[i].hw);
    }
    printf("FIPR/FTRV/FMAC: %d of %d hardware rows match\n", ok, rows);
    sh4_set_fpscr(c, 0x00040000u);
    rows = ok = 0;
    for (size_t i = 0; i < sizeof k_fsrra / sizeof k_fsrra[0]; i++) {
        uint32_t r = sh4_fsrra(c, k_fsrra[i].x);
        rows++; ok += r == k_fsrra[i].hw;
        if (k_fsrra[i].known_diff) CHECK(r != k_fsrra[i].hw && (r - k_fsrra[i].hw + 1u) <= 2u);
        else CHECK_EQ(r, k_fsrra[i].hw);
    }
    printf("FSRRA: %d of %d hardware rows match\n", ok, rows);
    rows = ok = 0;
    for (size_t i = 0; i < sizeof k_fsca / sizeof k_fsca[0]; i++) {
        c->fpul = k_fsca[i].a;
        sh4_fsca(c, 0);
        int d = (c->fr[0].u != k_fsca[i].s) | (c->fr[1].u != k_fsca[i].co) << 1;
        rows += 2; ok += !(d & 1) + !(d & 2);
        CHECK_EQ(d, k_fsca[i].known_diff);
    }
    printf("FSCA: %d of %d hardware values match\n", ok, rows);
}

/* FMAC: our double-based fused path against the host's FMA3 instruction
 * (when the CPU has it), on random and near-halfway inputs, RN and RZ. */
#if defined(__clang__) && (defined(__x86_64__) || defined(_M_X64))
#include <immintrin.h>
#include <intrin.h>
__attribute__((target("fma"))) static float fma3_f(float a, float b, float d) {
    return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(d)));
}
__attribute__((target("xsave"))) static int have_fma3(void) {   /* xsave: _xgetbv (GNU-driver clang) */
    int r[4];
    __cpuid(r, 1);
    if (!((r[2] >> 12) & 1) || !((r[2] >> 27) & 1) || !((r[2] >> 28) & 1)) return 0;  /* FMA OSXSAVE AVX */
    return (_xgetbv(0) & 6) == 6;
}
#define HAVE_FMA3_TEST 1
#endif

static uint64_t g_rng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd32(void) {
    g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17;
    return (uint32_t)(g_rng >> 16);
}
/* a float with a random exponent near 2^0 and a mantissa that is often short */
static float rnd_float(void) {
    uint32_t m = rnd32() & 0x7FFFFFu;
    if (rnd32() & 1) m &= 0x7FF000u | (rnd32() & 0xFu);
    uint32_t e = 127 - 20 + rnd32() % 41;
    return fu((rnd32() & 0x80000000u) | e << 23 | m);
}

static void test_fmac_fused(sh4_ctx *c) {
#ifdef HAVE_FMA3_TEST
    if (!have_fma3()) { printf("FMAC vs FMA3: skipped (no FMA3)\n"); return; }
    long n = 0, bad = 0, ties = 0;
    for (int rz = 0; rz < 2; rz++) {
        sh4_set_fpscr(c, 0x00040000u | (uint32_t)rz);
        for (int i = 0; i < 2000000; i++) {
            float a = rnd_float(), b = rnd_float(), d;
            double ab = (double)a * b;
            switch (i & 3) {
            case 0: d = rnd_float(); break;
            case 1: d = (float)-ab; break;                                  /* cancellation */
            default: {                                                      /* near a halfway point */
                int ex; frexp(ab, &ex);
                d = (float)ldexp((double)(int)(rnd32() % 2000) - 1000.0, ex - 40 - (int)(rnd32() % 40));
                break;
            }
            }
            double r = ab + (double)d;
            ties += (sh4_dbits(r) & 0x1FFFFFFFu) == 0x10000000u;
            float x = sh4_fmac(c, a, b, d), y = fma3_f(a, b, d);
            n++;
            if (fbits(x) != fbits(y) && !(x != x && y != y)) {
                if (bad++ < 5) fprintf(stderr, "  fmac %08X*%08X+%08X rz=%d: ours %08X fma3 %08X\n",
                                       fbits(a), fbits(b), fbits(d), rz, fbits(x), fbits(y));
            }
        }
    }
    printf("FMAC vs FMA3: %ld cases (%ld at a double-rounding halfway point), %ld differ\n", n, ties, bad);
    CHECK(bad == 0);
    CHECK(ties > 1000);
    sh4_set_fpscr(c, 0x00040000u);
#else
    (void)c;
#endif
}

/* ---- the runtime's fast forms (sh4_fpu_fast.h) against the vendored
 * model itself (third_party/sh4_fpu_approx/sh4_fpu_approx.h) ---- */

/* minimal SHA-256 (FIPS 180-4) for the FSCA table check */
static uint32_t ror32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
static void sha256(const uint8_t *msg, size_t len, uint8_t out[32]) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    size_t nblk = (len + 9 + 63) / 64;
    for (size_t b = 0; b < nblk; b++) {
        uint8_t blk[64];
        uint32_t w[64];
        for (int i = 0; i < 64; i++) {
            size_t p = b * 64 + (size_t)i;
            uint64_t bits = (uint64_t)len * 8;
            if (p < len) blk[i] = msg[p];
            else if (p == len) blk[i] = 0x80;
            else if (b == nblk - 1 && i >= 56) blk[i] = (uint8_t)(bits >> (8 * (63 - i)));
            else blk[i] = 0;
        }
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t)blk[4 * i] << 24 | (uint32_t)blk[4 * i + 1] << 16 | (uint32_t)blk[4 * i + 2] << 8 | blk[4 * i + 3];
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], bb = h[1], cc = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = hh + (ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            uint32_t t2 = (ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22)) + ((a & bb) ^ (a & cc) ^ (bb & cc));
            hh = g; g = f; f = e; e = d + t1; d = cc; cc = bb; bb = a; a = t1 + t2;
        }
        h[0] += a; h[1] += bb; h[2] += cc; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    for (int i = 0; i < 8; i++) for (int j = 0; j < 4; j++) out[4 * i + j] = (uint8_t)(h[i] >> (24 - 8 * j));
}

/* FSCA: the runtime's tables hash to the published SHA-256 of the hardware
 * table (github.com/GeneralAtrox/sh4-fsca-rom: sin for a = 0..65535, float32
 * LE), in both modes, and FSCA returns sin(a), sin(a + 0x4000). */
static void test_fsca_tables(sh4_ctx *c) {
    static const char *want[2] = {"500664c1e60659a3210c020db24e9c534beb6f8c6bea354e052424c2b91669bd",
                                  "1eb396fa419325cafb4130a9d6d47e5deeb13ee40655ba386374f771393d5ef8"};
    static uint8_t buf[65536 * 4];
    int bad = 0;
    for (int rz = 0; rz < 2; rz++) {
        sh4_set_fpscr(c, 0x00040000u | (uint32_t)rz);
        for (uint32_t a = 0; a < 65536u; a++) {
            c->fpul = a | (rnd32() << 16);                      /* FPUL[31:16] is ignored */
            sh4_fsca(c, 2);
            uint32_t s = c->fr[2].u, co = c->fr[3].u;
            memcpy(buf + 4 * a, &s, 4);                         /* x86: little-endian */
            if (s != sh4ax_fsca_sin(a, rz) || co != sh4ax_fsca_cos(a, rz)) bad++;
        }
        uint8_t h[32];
        char hex[65];
        sha256(buf, sizeof buf, h);
        for (int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", h[i]);
        printf("FSCA %s table SHA-256 %s (%s)\n", rz ? "RZ" : "RN", hex, strcmp(hex, want[rz]) ? "MISMATCH" : "published");
        CHECK(strcmp(hex, want[rz]) == 0);
    }
    CHECK_EQ(bad, 0);
    sh4_set_fpscr(c, 0x00040000u);
}

/* a random operand: often normal, sometimes zero, denormal, inf, NaN, tiny or huge */
static uint32_t rnd_operand(int special) {
    uint32_t sign = rnd32() & 0x80000000u, man = rnd32() & 0x7FFFFFu;
    if (!special) return sign | ((105u + rnd32() % 40u) << 23) | ((rnd32() & 1) ? man : man & 0x7FF000u);
    switch (rnd32() % 12) {
    case 0: return sign;
    case 1: return sign | man;
    case 2: return sign | 0x7F800000u;
    case 3: return sign | 0x7F800000u | (man ? man : 1u);
    case 4: return sign | ((1u + rnd32() % 40u) << 23) | man;
    case 5: return sign | ((215u + rnd32() % 39u) << 23) | man;
    default: return sign | ((90u + rnd32() % 70u) << 23) | man;
    }
}

/* the vendored model with probe disc 3's correction: with DN = 1 a result
 * below 2^-126 is rounded at the denormal position and kept if that gives
 * 2^-126 (the model flushes it).  That is the model's DN = 0 rounding with
 * denormal operands read as zero. */
static uint32_t hw_dot(const uint32_t *mul, int ms, const uint32_t *rec, int rs, int rz, int dn) {
    uint32_t cause, r = sh4_fipr__dot(mul, ms, rec, rs, rz, dn, &cause);
    if (dn && (r & 0x7FFFFFFFu) == 0) {
        uint32_t m2[16], r2[16];
        for (int k = 0; k < 4; k++) {
            uint32_t a = mul[k * ms], b = rec[k * rs];
            m2[k] = (a & 0x7F800000u) ? a : (a & 0x80000000u);
            r2[k] = (b & 0x7F800000u) ? b : (b & 0x80000000u);
        }
        uint32_t r0 = sh4_fipr__dot(m2, 1, r2, 1, rz, 0, &cause);
        if ((r0 & 0x7FFFFFFFu) == 0x00800000u) return r0;
    }
    return r;
}

/* FIPR / FTRV through sh4_fipr / sh4_ftrv (RN/RZ x DN 0/1) and FSRRA through
 * sh4_fsrra against the vendored model, and the fast Booth array against the
 * model's on random signed operands. */
static void test_fpu_model(sh4_ctx *c) {
    long bad = 0, n = 0;
    for (long i = 0; i < 4000000; i++) {
        int wr = 1 + (int)(rnd32() % 30), wm = 1 + (int)(rnd32() % 28);
        int64_t rec = (int64_t)(((uint64_t)rnd32() << 32 | rnd32()) & (((uint64_t)1 << wr) - 1)) - ((rnd32() & 1) ? (int64_t)1 << (wr - 1) : 0);
        int64_t mul = (int64_t)(((uint64_t)rnd32() << 32 | rnd32()) & (((uint64_t)1 << wm) - 1)) - ((rnd32() & 1) ? (int64_t)1 << (wm - 1) : 0);
        n++;
        if (sh4f_arr(rec, mul) != sh4_fpu__arr(rec, mul) && bad++ < 5) fprintf(stderr, "  arr(%lld, %lld)\n", (long long)rec, (long long)mul);
    }
    /* every low 18 bits of rec (all the Booth digits that are not exact) with
     * 16 multiplicands each; tools/fpu_verify does all 2^34 low-bit pairs */
    for (uint32_t r = 0; r < (1u << 18); r++) {
        int64_t rec = (int64_t)r + ((int64_t)(rnd32() & 0x3FF) - 512) * ((int64_t)1 << 18);
        for (int k = 0; k < 16; k++, n++) {
            int64_t mul = (int64_t)(rnd32() & 0x1FFFFFFu) - ((int64_t)1 << 24);
            if (sh4f_arr(rec, mul) != sh4_fpu__arr(rec, mul) && bad++ < 5) fprintf(stderr, "  arr(%lld, %lld)\n", (long long)rec, (long long)mul);
        }
    }
    printf("Booth array: %ld of %ld differ from the model\n", bad, n);
    CHECK(bad == 0);
    bad = n = 0;
    for (long i = 0; i < 400000; i++) {
        int special = (i & 3) == 0;
        uint32_t fpscr = (uint32_t)(i >> 2 & 1) | ((uint32_t)(i >> 3 & 1) << 18);   /* RM, DN */
        int rz = (int)(fpscr & 1), dn = (int)(fpscr >> 18 & 1);
        sh4_set_fpscr(c, fpscr);
        uint32_t a[4], b[4], x[16], v[4];
        for (int k = 0; k < 4; k++) { a[k] = rnd_operand(special); b[k] = rnd_operand(special); }
        for (int k = 0; k < 16; k++) x[k] = rnd_operand(special);
        for (int k = 0; k < 4; k++) { c->fr[k].u = a[k]; c->fr[12 + k].u = b[k]; }
        sh4_fipr(c, 12, 0);                                    /* FIPR FV0,FV12 -> FR15 */
        uint32_t want = hw_dot(a, 1, b, 1, rz, dn);
        n++;
        if (c->fr[15].u != want && bad++ < 5) fprintf(stderr, "  fipr rz%d dn%d: %08X model %08X\n", rz, dn, c->fr[15].u, want);
        for (int k = 0; k < 16; k++) c->xf[k].u = x[k];
        for (int k = 0; k < 4; k++) c->fr[4 + k].u = v[k] = a[k];
        sh4_ftrv(c, 4);                                        /* FTRV XMTRX,FV4 */
        for (int r = 0; r < 4; r++) {
            uint32_t w = hw_dot(v, 1, x + r, 4, rz, dn);
            n++;
            if (c->fr[4 + r].u != w && bad++ < 5) fprintf(stderr, "  ftrv row %d: %08X model %08X\n", r, c->fr[4 + r].u, w);
        }
    }
    printf("FIPR/FTRV: %ld of %ld results differ from the model\n", bad, n);
    CHECK(bad == 0);
    /* both forms (SSE2; AVX2 when the CPU has it; sh4_fipr/sh4_ftrv above use
     * one of them) on matrices kept for several vectors, with zeros */
    bad = n = 0;
    {
        static sh4f_mcache mc1, mc2;
        int avx2 = 0;
#ifdef SH4F_HAVE_AVX2_FTRV
        avx2 = sh4f_have_avx2();
#endif
        uint32_t x[16], v[4], o1[4], o2[4];
        for (long i = 0; i < 200000; i++) {
            int rz = (int)(i & 1), dn = (int)(i >> 1 & 1), special = (i & 63) == 0;
            if ((i & 7) == 0)
                for (int k = 0; k < 16; k++) x[k] = (rnd32() % 5 == 0) ? rnd32() & 0x80000000u : rnd_operand(special);
            for (int k = 0; k < 4; k++) v[k] = (rnd32() % 6 == 0) ? rnd32() & 0x80000000u : rnd_operand(special);
            sh4f_ftrv(v, x, rz, dn, &mc1, o1);
#ifdef SH4F_HAVE_AVX2_FTRV
            if (avx2) sh4f_ftrv_avx2(v, x, rz, dn, &mc2, o2);
#endif
            for (int r = 0; r < 4; r++, n++) {
                uint32_t w = hw_dot(v, 1, x + r, 4, rz, dn);
                if (o1[r] != w && bad++ < 5) fprintf(stderr, "  ftrv sse2 row %d: %08X model %08X\n", r, o1[r], w);
                if (avx2 && o2[r] != w && bad++ < 5) fprintf(stderr, "  ftrv avx2 row %d: %08X model %08X\n", r, o2[r], w);
            }
            {
                uint32_t w = hw_dot(v, 1, x, 1, rz, dn), f = sh4f_dot(v, 1, x, 1, rz, dn);
                n++;
                if (f != w && bad++ < 5) fprintf(stderr, "  fipr sse2: %08X model %08X\n", f, w);
#ifdef SH4F_HAVE_AVX2_FTRV
                if (avx2 && (f = sh4f_fipr_avx2(v, x, rz, dn)) != w && bad++ < 5) fprintf(stderr, "  fipr avx2: %08X model %08X\n", f, w);
#endif
            }
        }
        printf("FIPR/FTRV fast forms (SSE2%s): %ld of %ld results differ from the model\n", avx2 ? ", AVX2" : "", bad, n);
        CHECK(bad == 0);
    }
    bad = n = 0;
    for (int rz = 0; rz < 2; rz++) {
        sh4_set_fpscr(c, 0x00040000u | (uint32_t)rz);
        for (uint32_t xb = 0x3F800000u; xb < 0x40800000u; xb++, n++)
            if (sh4_fsrra(c, xb) != sh4ax_fsrra(xb, rz) && bad++ < 5) fprintf(stderr, "  fsrra %08X rz%d\n", xb, rz);
        for (int i = 0; i < 1000000; i++, n++) {
            uint32_t xb = (i & 15) ? rnd32() ^ (rnd32() << 16) : rnd_operand(1);
            if (sh4_fsrra(c, xb) != sh4ax_fsrra(xb, rz) && bad++ < 5) fprintf(stderr, "  fsrra %08X rz%d\n", xb, rz);
        }
    }
    printf("FSRRA: %ld of %ld results differ from the model ([1, 4) in RN and RZ, plus random)\n", bad, n);
    CHECK(bad == 0);
    sh4_set_fpscr(c, 0x00040000u);
}

/* probe disc 3 (real hardware, DN = 1): results just below 2^-126 that round
 * up to it at the denormal position are kept, in FTRV, FMUL and FDIV */
static void test_hw3_tiny(sh4_ctx *c) {
    static const uint32_t m1[16] = {0x3F800001, 0x00800000, 0x40000000, 0xC0400000, 0x33800000, 0x3F000000,
                                    0x40400000, 0x00000001, 0xB3800000, 0x00000000, 0x40800000, 0x3F800000,
                                    0x3F800000, 0x80000000, 0x40A00000, 0x3E800000};
    static const uint32_t v[4] = {0x3F7FFFFF, 0x00000002, 0x3F800000, 0xBF800000};
    static const uint32_t hw[4] = {0x00000000, 0x00800000, 0x3F7FFFFE, 0xC00FFFFF};
    sh4_set_fpscr(c, 0x00040000u);
    for (int k = 0; k < 16; k++) c->xf[k].u = m1[k];
    for (int k = 0; k < 4; k++) c->fr[4 + k].u = v[k];
    sh4_ftrv(c, 4);
    for (int k = 0; k < 4; k++) CHECK(c->fr[4 + k].u == hw[k]);
    volatile sh4_freg a, b;           /* volatile: no constant folding without FTZ */
    sh4_freg r;
    a.u = 0x3F7FFFFF; b.u = 0x00800000;
    r.f = sh4_fmul(c, a.f, b.f); CHECK(r.u == 0x00800000u);
    a.u = 0xBF7FFFFF;
    r.f = sh4_fmul(c, a.f, b.f); CHECK(r.u == 0x80800000u);
    a.u = 0x00800000; b.u = 0x3F000000;
    r.f = sh4_fmul(c, a.f, b.f); CHECK(r.u == 0x00000000u);
    a.u = 0x00FFFFFF; b.u = 0x40000000;
    r.f = sh4_fdiv(c, a.f, b.f); CHECK(r.u == 0x00800000u);
    a.u = 0x3F7FFFFF; b.u = 0x00800000;
    r.f = sh4_fmac(c, a.f, b.f, 0.0f); CHECK(r.u == 0x00800000u);
    sh4_set_fpscr(c, 0x00040001u);                      /* RZ: flushed */
    r.f = sh4_fmul(c, a.f, b.f); CHECK(r.u == 0x00000000u);
    a.u = 0x00FFFFFF; b.u = 0x40000000;
    r.f = sh4_fdiv(c, a.f, b.f); CHECK(r.u == 0x00000000u);
    sh4_set_fpscr(c, 0x00040000u);
}

int main(void) {
    sh4_ctx *c = (sh4_ctx *)calloc(1, sizeof *c);
    if (!c || sh4_mem_init(c) != 0) return 1;

    test_div1(c);
    test_divu_chain();
    test_hw3_tiny(c);
    test_shifts();
    test_mac(c);
    test_fsca(c);
    test_banks(c);
    test_sq(c);
    test_fp_modes(c);
    test_fpu_hardware(c);
    test_fmac_fused(c);
    test_fsca_tables(c);
    test_fpu_model(c);

    printf("test_helpers: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
