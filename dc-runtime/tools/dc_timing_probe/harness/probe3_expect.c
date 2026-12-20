/* probe3_expect: expected values for hardware probe disc 3 (probe3.s).
 *
 * Original work, MIT licence (part of illbleed-recomp).  The FIPR / FTRV /
 * FSCA / FSRRA values come from the bit-exact model in
 * third_party/sh4_fpu_approx/sh4_fpu_approx.h (MIT, Stefanos Kornilios
 * Mitsis Poiitidis); the plain IEEE operations (FADD .. FTRC) are computed
 * the way illbleed-recomp's runtime computes them: SSE single precision with
 * MXCSR = FTZ|DAZ (FPSCR.DN = 1) and the rounding mode of FPSCR.RM, FMAC
 * fused (FMA3), FTRC saturating as runtime/include/sh4.h's sh4_ftrc.
 *
 *   probe3_expect <out_dir>
 *
 * Writes, per test N (see TESTS below): tN_exp.bin (expected words, if the
 * test compares words exactly), tN_rz.bin (1 bit per expected word: the RZ
 * value is the RN table value minus this bit), tN_blk.bin (expected block
 * hashes); cases_special.bin / cases_edge.bin (case records) and
 * matrices.bin; tests.txt (one line per test, read by probe3_gen.py).
 *
 * Word hash (the disc computes the same): per block h = 0x811C9DC5, then
 * h = (h ^ w) * 0x01000193 for every recorded word; the total shown on screen
 * is the same hash over the block hashes.
 *
 * Operand generator (the disc has the same in SH-4 code): xorshift32
 * s ^= s << 13; s ^= s >> 17; s ^= s << 5; operand(e0) from r = next():
 * sign = bit 31, exponent = e0 + bits 24-28, mantissa = bits 0-22, cleared
 * below bit 12 when bits 29-30 are 0.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <immintrin.h>
#include "../../../third_party/sh4_fpu_approx/sh4_fpu_approx.h"

static const char *g_out;
static FILE *g_list;

static uint32_t g_s;
static uint32_t rnd(void) { g_s ^= g_s << 13; g_s ^= g_s >> 17; g_s ^= g_s << 5; return g_s; }
static uint32_t opnd(uint32_t e0) {
    uint32_t r = rnd(), m = r & 0x7FFFFFu;
    if (((r >> 29) & 3u) == 0) m &= 0x7FF000u;
    return (r & 0x80000000u) | ((e0 + ((r >> 24) & 31u)) << 23) | m;
}

/* ---- a test: a stream of recorded words ---- */
typedef struct {
    uint32_t *w; size_t n, cap;
} stream;
static void put(stream *s, uint32_t v) {
    if (s->n == s->cap) { s->cap = s->cap ? s->cap * 2 : 1 << 16; s->w = realloc(s->w, s->cap * 4); }
    s->w[s->n++] = v;
}
static uint32_t fnv(uint32_t h, uint32_t w) { return (h ^ w) * 0x01000193u; }

static void wfile(const char *name, const void *p, size_t n) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", g_out, name);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(p, 1, n, f) != n) { fprintf(stderr, "cannot write %s\n", path); exit(1); }
    fclose(f);
}

/* write test id: stream s (RN or the mode itself), block size B, the first
 * nfull words exact (exp table = rn's words, or s's when rn == NULL), rz bits
 * (when rn given: table = rn, bit = rn - s) */
static void emit_test(int id, const char *name, const stream *s, size_t B, size_t nfull,
                      const stream *rn, uint32_t mask) {
    char nm[64];
    if (s->n % B) { fprintf(stderr, "%s: %zu words not a multiple of %zu\n", name, s->n, B); exit(1); }
    size_t nb = s->n / B;
    uint32_t *blk = malloc(nb * 4), tot = 0x811C9DC5u;
    for (size_t b = 0; b < nb; b++) {
        uint32_t h = 0x811C9DC5u;
        for (size_t k = 0; k < B; k++) h = fnv(h, s->w[b * B + k]);
        blk[b] = h;
        tot = fnv(tot, h);
    }
    snprintf(nm, sizeof nm, "t%d_blk.bin", id); wfile(nm, blk, nb * 4);
    int has_exp = nfull > 0, has_rz = 0;
    if (has_exp) {
        size_t ntab = (size_t)mask + 1 < nfull ? (size_t)mask + 1 : nfull;
        if (rn) {
            /* table from rn, bit = rn - s */
            size_t nbits = (ntab + 31) / 32;
            uint32_t *bits = calloc(nbits, 4);
            for (size_t k = 0; k < nfull; k++) {
                uint32_t a = rn->w[k & mask], z = s->w[k];
                if (a != z && a - 1u != z) {
                    fprintf(stderr, "%s word %zu: RZ %08X is not RN %08X or RN-1\n", name, k, z, a); exit(1);
                }
                if (k <= mask) { if (a != z) bits[k / 32] |= 1u << (k % 32); }
                else if (((bits[(k & mask) / 32] >> ((k & mask) % 32)) & 1u) != (a != z)) {
                    fprintf(stderr, "%s word %zu: rz bit differs from the wrapped entry\n", name, k); exit(1);
                }
            }
            snprintf(nm, sizeof nm, "t%d_rz.bin", id); wfile(nm, bits, nbits * 4);
            has_rz = 1;
            free(bits);
        } else {
            for (size_t k = ntab; k < nfull; k++)
                if (s->w[k] != s->w[k & mask]) { fprintf(stderr, "%s: mask table mismatch\n", name); exit(1); }
            snprintf(nm, sizeof nm, "t%d_exp.bin", id); wfile(nm, s->w, ntab * 4);
        }
    }
    fprintf(g_list, "%d %s %zu %zu %zu %u %d %d %08X\n", id, name, s->n, B, nfull, mask,
            has_exp && !has_rz ? id : (has_rz ? -1 : -2), has_rz, tot);
    printf("test %2d %-12s %9zu words, %5zu blocks, %6zu exact, total %08X\n", id, name, s->n, nb, nfull, tot);
    free(blk);
}

/* ---- IEEE ops as the runtime does them ---- */
static void set_mode(int rz) { _mm_setcsr(0x1F80u | 0x8040u | (rz ? 0x6000u : 0u)); }
static float bf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static uint32_t op_add(uint32_t a, uint32_t b) { return fb(_mm_cvtss_f32(_mm_add_ss(_mm_set_ss(bf(a)), _mm_set_ss(bf(b))))); }
static uint32_t op_sub(uint32_t a, uint32_t b) { return fb(_mm_cvtss_f32(_mm_sub_ss(_mm_set_ss(bf(a)), _mm_set_ss(bf(b))))); }
static uint32_t op_mul(uint32_t a, uint32_t b) { return fb(_mm_cvtss_f32(_mm_mul_ss(_mm_set_ss(bf(a)), _mm_set_ss(bf(b))))); }
static uint32_t op_div(uint32_t a, uint32_t b) { return fb(_mm_cvtss_f32(_mm_div_ss(_mm_set_ss(bf(a)), _mm_set_ss(bf(b))))); }
static uint32_t op_sqrt(uint32_t a) { return fb(_mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(bf(a))))); }
__attribute__((target("fma"))) static uint32_t op_fmac(uint32_t a, uint32_t b, uint32_t c) {
    return fb(_mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(bf(a)), _mm_set_ss(bf(b)), _mm_set_ss(bf(c)))));
}
static uint32_t op_float(uint32_t i) { return fb(_mm_cvtss_f32(_mm_cvtsi32_ss(_mm_setzero_ps(), (int)i))); }
static uint32_t op_ftrc(uint32_t a) {   /* runtime/include/sh4.h sh4_ftrc */
    float f = bf(a);
    if (f != f) return 0x80000000u;
    if (f >= 2147483648.0f) return 0x7FFFFFFFu;
    if (f < -2147483648.0f) return 0x80000000u;
    return (uint32_t)_mm_cvttss_si32(_mm_set_ss(f));
}

/* ---- case tables (probe3.s: 48-byte records) ---- */
enum { OP_FIPR, OP_FTRV, OP_FSCA, OP_FSRRA, OP_FADD, OP_FSUB, OP_FMUL, OP_FDIV, OP_FSQRT, OP_FMAC,
       OP_FLOAT, OP_FTRC };
typedef struct { uint32_t op, fpscr, in[8], nout, mtx; } rec_t;
static const char *const OPN[] = {"FIPR", "FTRV", "FSCA", "FSRRA", "FADD", "FSUB", "FMUL", "FDIV", "FSQRT", "FMAC",
                                  "FLOAT", "FTRC"};
static uint32_t g_mtx[4][16];
static int g_nmtx;

static void run_case(const rec_t *r, stream *s, int with_fpscr) {
    uint32_t f = r->fpscr, out[4] = {0}, n = r->nout;
    int rz = (f & 3u) == 1u, trap = 0;
    switch (r->op) {
    case OP_FIPR: trap = sh4_fipr_ex(r->in, r->in + 4, &f, &out[0]); break;
    case OP_FTRV: memcpy(out, r->in, 16); trap = sh4_ftrv_ex(g_mtx[r->mtx], out, &f); break;
    case OP_FSCA: trap = sh4_fsca_ex(r->in[0], &f, &out[0], &out[1]); break;
    case OP_FSRRA: trap = sh4_fsrra_ex(r->in[0], &f, &out[0]); break;
    default:
        if (!(f & 0x00040000u)) { fprintf(stderr, "edge case with DN=0\n"); exit(1); }
        set_mode(rz);
        switch (r->op) {
        case OP_FADD: out[0] = op_add(r->in[0], r->in[1]); break;
        case OP_FSUB: out[0] = op_sub(r->in[0], r->in[1]); break;
        case OP_FMUL: out[0] = op_mul(r->in[0], r->in[1]); break;
        case OP_FDIV: out[0] = op_div(r->in[0], r->in[1]); break;
        case OP_FSQRT: out[0] = op_sqrt(r->in[0]); break;
        case OP_FMAC: out[0] = op_fmac(r->in[0], r->in[1], r->in[2]); break;
        case OP_FLOAT: out[0] = op_float(r->in[0]); break;
        case OP_FTRC: out[0] = op_ftrc(r->in[0]); break;
        }
    }
    if (trap) { fprintf(stderr, "case op %u traps in the model: not allowed on the disc\n", r->op); exit(1); }
    for (uint32_t k = 0; k < n; k++) put(s, out[k]);
    if (with_fpscr) put(s, f);
}

static void special_cases(rec_t *v, int *pn) {
    int n = 0;
    const uint32_t DN1 = 0x00040000u, DN0 = 0u, RZ = 1u;
    const uint32_t PRESET = (0x3Fu << 12) | (0x15u << 2);     /* stale cause bits, some flags set */
#define R(o, f, nout_) (v[n] = (rec_t){(o), (f), {0}, (nout_), 0}, &v[n++])
    /* FSRRA: zeros, denormals, infinities, NaNs, negatives, exact powers, extremes */
    static const uint32_t rra1[] = {0x00000000, 0x80000000, 0x00000001, 0x807FFFFF, 0xBF800000, 0xFF800000,
                                    0x7F800000, 0x7F800001, 0x7FC00000, 0xFFFFFFFF, 0x3F800000, 0x40800000,
                                    0x3E800000, 0x7F7FFFFF, 0x00800000, 0x40000000};
    for (size_t i = 0; i < sizeof rra1 / 4; i++) R(OP_FSRRA, DN1, 1)->in[0] = rra1[i];
    static const uint32_t rra0[] = {0x80000001, 0x00000000, 0x3F800000, 0x80800000};
    for (size_t i = 0; i < sizeof rra0 / 4; i++) R(OP_FSRRA, DN0, 1)->in[0] = rra0[i];
    R(OP_FSRRA, DN1 | RZ, 1)->in[0] = 0x40400000;
    R(OP_FSRRA, DN1 | RZ, 1)->in[0] = 0x00800000;
    R(OP_FSRRA, DN1 | PRESET, 1)->in[0] = 0x3F800000;
    R(OP_FSRRA, DN1 | PRESET, 1)->in[0] = 0x7F800000;          /* +inf: no cause at all */
    /* FSCA: always inexact, cause rewritten, upper FPUL bits ignored */
    R(OP_FSCA, DN1, 2)->in[0] = 0;
    R(OP_FSCA, DN1 | PRESET, 2)->in[0] = 0x8000;
    R(OP_FSCA, DN0 | RZ, 2)->in[0] = 0x2AAB;
    R(OP_FSCA, DN1, 2)->in[0] = 0xABCD0001u;
    /* FIPR */
    {
        static const uint32_t c[][8] = {
            {0, 0, 0, 0, 0, 0, 0, 0},                                                  /* 0*0: +0, U I */
            {0x80000000, 0x80000000, 0x80000000, 0x80000000, 0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000},
            {0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000},
            {0x7F800000, 0x3F800000, 0, 0, 0x3F800000, 0x3F800000, 0, 0},              /* +inf */
            {0x3F800000, 0x7F800000, 0x7F800000, 0, 0x3F800000, 0xBF800000, 0xBF800000, 0}, /* quirk: +inf */
            {0x7F800000, 0, 0, 0, 0, 0, 0, 0},                                         /* inf*0: NaN V */
            {0x7F800000, 0xFF800000, 0, 0, 0x3F800000, 0x3F800000, 0, 0},              /* inf-inf: NaN V */
            {0x7F800001, 0x3F800000, 0, 0, 0x3F800000, 0x3F800000, 0, 0},              /* quiet NaN */
            {0x7FC00000, 0x3F800000, 0, 0, 0x3F800000, 0x3F800000, 0, 0},              /* signalling NaN */
            {0x7F000000, 0x7F000000, 0x7F000000, 0x7F000000, 0x40000000, 0x40000000, 0x40000000, 0x40000000},
            {0x3F800000, 0xBF800000, 0, 0, 0x3F800000, 0x3F800000, 0, 0},              /* exact 0: +0 */
            {0x00800000, 0, 0, 0, 0x3F000000, 0, 0, 0},                                /* 2^-127 */
            {0x00000001, 0x00000003, 0, 0, 0x7F000000, 0x7F000000, 0, 0},              /* denormal operands */
            {0x3F800001, 0x33800000, 0x33000000, 0xB3800000, 0x3F7FFFFF, 0x3F800000, 0x3F800000, 0x3F800000},
        };
        for (size_t i = 0; i < sizeof c / sizeof c[0]; i++)
            for (int m = 0; m < 4; m++) {
                if (m == 3 && i > 2) continue;
                uint32_t f = m == 0 ? DN1 : m == 1 ? (DN1 | RZ) : m == 2 ? DN0 : (DN1 | PRESET);
                memcpy(R(OP_FIPR, f, 1)->in, c[i], 32);
            }
    }
    /* FTRV: a matrix with infinities and zeros */
    {
        static const uint32_t m0[16] = {   /* column major: XF[i + 4j] = row i, column j */
            0x3F800000, 0x7F800000, 0x00000000, 0x3F800000,
            0x00000000, 0x00000000, 0x3F800000, 0x3F800000,
            0x00000000, 0x00000000, 0x7F7FFFFF, 0x3F800000,
            0x00000000, 0x00000000, 0x7F7FFFFF, 0x3F800000};
        static const uint32_t m1[16] = {
            0x3F800001, 0x00800000, 0x40000000, 0xC0400000,
            0x33800000, 0x3F000000, 0x40400000, 0x00000001,
            0xB3800000, 0x00000000, 0x40800000, 0x3F800000,
            0x3F800000, 0x80000000, 0x40A00000, 0x3E800000};
        memcpy(g_mtx[0], m0, 64); memcpy(g_mtx[1], m1, 64); g_nmtx = 2;
        static const uint32_t vs[][4] = {
            {0x3F800000, 0x40000000, 0x40400000, 0x00000000},
            {0x00000000, 0x40000000, 0x40400000, 0x3F800000},
            {0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000},
            {0x3F7FFFFF, 0x00000002, 0x3F800000, 0xBF800000}};
        for (int mi = 0; mi < 2; mi++)
            for (size_t i = 0; i < 4; i++)
                for (int m = 0; m < 3; m++) {
                    uint32_t f = m == 0 ? DN1 : m == 1 ? (DN1 | RZ) : DN0;
                    rec_t *r = R(OP_FTRV, f, 4);
                    memcpy(r->in, vs[i], 16);
                    r->mtx = (uint32_t)mi;
                }
    }
#undef R
    *pn = n;
}

static void edge_cases(rec_t *v, int *pn) {
    int n = 0;
    static const struct { uint32_t op, a, b, c; } e[] = {
        {OP_FMUL, 0x00800000, 0x3F000000, 0}, {OP_FMUL, 0x3F7FFFFF, 0x00800000, 0},
        {OP_FMUL, 0x3F7FFFFF, 0x00800001, 0}, {OP_FMUL, 0x3F800001, 0x007FFFFF, 0},
        {OP_FMUL, 0x80800000, 0x3F000000, 0}, {OP_FMUL, 0x3F7FFFFE, 0x00800001, 0},
        {OP_FMUL, 0x7F7FFFFF, 0x40000000, 0},
        {OP_FADD, 0x00800000, 0x80800001, 0}, {OP_FADD, 0x00000001, 0x00000000, 0},
        {OP_FADD, 0x3F800000, 0xBF800000, 0}, {OP_FADD, 0x00800001, 0x80800000, 0},
        {OP_FADD, 0x7F7FFFFF, 0x7F7FFFFF, 0}, {OP_FADD, 0x80000000, 0x80000000, 0},
        {OP_FADD, 0x80000000, 0x00000000, 0}, {OP_FADD, 0x00FFFFFF, 0x80800000, 0},
        {OP_FSUB, 0x00800000, 0x00000001, 0}, {OP_FSUB, 0x3F800000, 0x3F800000, 0},
        {OP_FDIV, 0x00800000, 0x40000000, 0}, {OP_FDIV, 0x3F800000, 0x00000000, 0},
        {OP_FDIV, 0xBF800000, 0x00000000, 0}, {OP_FDIV, 0x3F800000, 0x80000000, 0},
        {OP_FDIV, 0x7F7FFFFF, 0x3F000000, 0}, {OP_FDIV, 0x00800000, 0x3F7FFFFF, 0},
        {OP_FDIV, 0x3F800000, 0x40400000, 0}, {OP_FDIV, 0x3F800000, 0x007FFFFF, 0},
        {OP_FDIV, 0x00FFFFFF, 0x40000000, 0},
        {OP_FSQRT, 0x80000000, 0, 0}, {OP_FSQRT, 0x00000001, 0, 0}, {OP_FSQRT, 0x7F800000, 0, 0},
        {OP_FSQRT, 0x00800000, 0, 0}, {OP_FSQRT, 0x40000000, 0, 0},
        {OP_FMAC, 0x3F800000, 0x3F800000, 0xBF800000}, {OP_FMAC, 0x00800000, 0x3F000000, 0x00000000},
        {OP_FMAC, 0x3F800000, 0x00800000, 0x80000001}, {OP_FMAC, 0x3F800001, 0x3F7FFFFF, 0xBF800000},
        {OP_FMAC, 0x00800000, 0x3F800001, 0x80800000}, {OP_FMAC, 0x80000000, 0x3F800000, 0x00000000},
        {OP_FLOAT, 0x7FFFFFFF, 0, 0}, {OP_FLOAT, 0x80000001, 0, 0}, {OP_FLOAT, 16777217, 0, 0},
        {OP_FLOAT, 16777219, 0, 0}, {OP_FLOAT, (uint32_t)-16777217, 0, 0}, {OP_FLOAT, 0x80000000, 0, 0},
        {OP_FTRC, 0x4EFFFFFF, 0, 0}, {OP_FTRC, 0x4F000000, 0, 0}, {OP_FTRC, 0xCF000000, 0, 0},
        {OP_FTRC, 0xCF000001, 0, 0}, {OP_FTRC, 0x7F800000, 0, 0}, {OP_FTRC, 0xFF800000, 0, 0},
        {OP_FTRC, 0x7FBFFFFF, 0, 0}, {OP_FTRC, 0xBF666666, 0, 0}, {OP_FTRC, 0x00000001, 0, 0},
        {OP_FTRC, 0xFFFFFFFF, 0, 0},
    };
    for (int rz = 0; rz < 2; rz++)
        for (size_t i = 0; i < sizeof e / sizeof e[0]; i++)
            v[n++] = (rec_t){e[i].op, 0x00040000u | (uint32_t)rz, {e[i].a, e[i].b, e[i].c}, 1, 0};
    *pn = n;
}

static void write_cases(const char *name, const rec_t *v, int n) {
    wfile(name, v, (size_t)n * sizeof *v);
}

/* ---- the tests ---- */
#define SEED_FIPR1 0x1234ABCDu
#define SEED_FIPR0 0x0BADF00Du
#define SEED_FTRV  0x5EED1234u
#define SEED_BASIC 0x13579BDFu

static void gen_fipr(stream *s, uint32_t seed, uint32_t e0a, uint32_t e0b, int rz, int dn, size_t nvec) {
    g_s = seed;
    for (size_t i = 0; i < nvec; i++) {
        uint32_t a[4], b[4], f = (dn ? 0x00040000u : 0u) | (rz ? 1u : 0u), r = 0;
        for (int k = 0; k < 4; k++) a[k] = opnd(e0a);
        for (int k = 0; k < 4; k++) b[k] = opnd(e0b);
        sh4_fipr_ex(a, b, &f, &r);
        put(s, r);
    }
}
static void gen_ftrv(stream *s, int rz, size_t nvec) {
    g_s = SEED_FTRV;
    for (size_t i = 0; i < nvec; i++) {
        uint32_t m[16], v[4], f = 0x00040000u | (rz ? 1u : 0u);
        for (int k = 0; k < 16; k++) m[k] = opnd(112);
        for (int k = 0; k < 4; k++) v[k] = opnd(112);
        sh4_ftrv_ex(m, v, &f);
        for (int k = 0; k < 4; k++) put(s, v[k]);
    }
}
static void gen_basic(stream *s, int rz, size_t n) {
    g_s = SEED_BASIC;
    set_mode(rz);
    for (size_t i = 0; i < n; i++) {
        uint32_t a = opnd(112), b = opnd(112), c = opnd(112), r = rnd(), x = opnd(128);
        uint32_t iv = (uint32_t)((int32_t)r >> (r & 31u));
        put(s, op_add(a, b)); put(s, op_sub(a, b)); put(s, op_mul(a, b)); put(s, op_div(a, b));
        put(s, op_sqrt(a & 0x7FFFFFFFu)); put(s, op_fmac(a, b, c)); put(s, op_float(iv)); put(s, op_ftrc(x));
    }
    set_mode(0);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: probe3_expect <out_dir>\n"); return 2; }
    g_out = argv[1];
    char path[1024];
    snprintf(path, sizeof path, "%s/tests.txt", g_out);
    g_list = fopen(path, "w");
    if (!g_list) return 1;
    stream rn = {0}, rz = {0};
    /* 0/1 FSCA: sin of a = 0..65535, then cos of a = k - 0x4000 (expected sin[k]) */
    for (int m = 0; m < 2; m++) {
        stream *s = m ? &rz : &rn;
        for (uint32_t a = 0; a < 65536; a++) put(s, sh4_fsca_sin(a, m));
        for (uint32_t k = 0; k < 65536; k++) put(s, sh4_fsca_cos((k - 0x4000u) & 0xFFFFu, m));
    }
    emit_test(0, "FSCA_RN", &rn, 65536, rn.n, NULL, 0xFFFF);
    emit_test(1, "FSCA_RZ", &rz, 65536, rz.n, &rn, 0xFFFF);
    rn.n = rz.n = 0;
    /* 2/3 FSRRA [1, 4): every input, block hashes only */
    for (uint32_t x = 0x3F800000u; x < 0x40800000u; x++) { put(&rn, sh4_fsrra(x, 0)); put(&rz, sh4_fsrra(x, 1)); }
    emit_test(2, "RRA14_RN", &rn, 16384, 0, NULL, 0xFFFFFFFFu);
    emit_test(3, "RRA14_RZ", &rz, 16384, 0, NULL, 0xFFFFFFFFu);
    rn.n = rz.n = 0;
    /* 4/5 FSRRA over every exponent: x_i = 0x00800000 + i * 130000 + ((i * 12347) & 0x7FFF) */
    for (uint32_t i = 0; i < 16384; i++) {
        uint32_t x = 0x00800000u + i * 130000u + ((i * 12347u) & 0x7FFFu);
        put(&rn, sh4_fsrra(x, 0)); put(&rz, sh4_fsrra(x, 1));
    }
    emit_test(4, "RRAALL_RN", &rn, 16384, rn.n, NULL, 0xFFFFFFFFu);
    emit_test(5, "RRAALL_RZ", &rz, 16384, rz.n, &rn, 0xFFFFFFFFu);
    rn.n = rz.n = 0;
    /* 6-9 FIPR random vectors (DN = 1: exponents 112..143; DN = 0: FVm 0..31, FVn 80..111) */
    gen_fipr(&rn, SEED_FIPR1, 112, 112, 0, 1, 262144);
    gen_fipr(&rz, SEED_FIPR1, 112, 112, 1, 1, 262144);
    emit_test(6, "FIPR_RN", &rn, 4096, 4096, NULL, 0xFFFFFFFFu);
    emit_test(7, "FIPR_RZ", &rz, 4096, 4096, &rn, 0xFFFFFFFFu);
    rn.n = rz.n = 0;
    gen_fipr(&rn, SEED_FIPR0, 0, 80, 0, 0, 262144);
    gen_fipr(&rz, SEED_FIPR0, 0, 80, 1, 0, 262144);
    emit_test(8, "FIPR0_RN", &rn, 4096, 4096, NULL, 0xFFFFFFFFu);
    emit_test(9, "FIPR0_RZ", &rz, 4096, 4096, &rn, 0xFFFFFFFFu);
    rn.n = rz.n = 0;
    /* 10/11 FTRV */
    gen_ftrv(&rn, 0, 65536);
    gen_ftrv(&rz, 1, 65536);
    emit_test(10, "FTRV_RN", &rn, 16384, 4096, NULL, 0xFFFFFFFFu);
    emit_test(11, "FTRV_RZ", &rz, 16384, 4096, &rn, 0xFFFFFFFFu);
    rn.n = rz.n = 0;
    /* 12 special cases (values + FPSCR after) */
    {
        static rec_t v[512];
        int n;
        special_cases(v, &n);
        stream s = {0};
        for (int i = 0; i < n; i++) run_case(&v[i], &s, 1);
        size_t B = s.n;
        emit_test(12, "SPECIAL", &s, B, s.n, NULL, 0xFFFFFFFFu);
        write_cases("cases_special.bin", v, n);
        wfile("matrices.bin", g_mtx, (size_t)g_nmtx * 64);
        fprintf(g_list, "cases 12 %d\n", n);
        /* stream index -> case, for the results README */
        snprintf(path, sizeof path, "%s/special_index.txt", g_out);
        FILE *f = fopen(path, "w");
        size_t k = 0;
        for (int i = 0; i < n; i++) {
            fprintf(f, "word %3zu case %3d %-5s fpscr %08X in %08X %08X %08X %08X %08X %08X %08X %08X mtx %u ->",
                    k, i, OPN[v[i].op], v[i].fpscr, v[i].in[0], v[i].in[1], v[i].in[2], v[i].in[3], v[i].in[4],
                    v[i].in[5], v[i].in[6], v[i].in[7], v[i].mtx);
            for (uint32_t j = 0; j <= v[i].nout; j++) fprintf(f, " %08X", s.w[k + j]);
            fprintf(f, "\n");
            k += v[i].nout + 1;
        }
        fclose(f);
        free(s.w);
    }
    /* 13/14 plain IEEE operations, random */
    gen_basic(&rn, 0, 8192);
    gen_basic(&rz, 1, 8192);
    emit_test(13, "BASIC_RN", &rn, 8192, 16384, NULL, 0xFFFFFFFFu);
    emit_test(14, "BASIC_RZ", &rz, 8192, 16384, &rn, 0xFFFFFFFFu);
    /* 15 edge cases of the plain operations (values) */
    {
        static rec_t v[256];
        int n;
        edge_cases(v, &n);
        stream s = {0};
        for (int i = 0; i < n; i++) run_case(&v[i], &s, 0);
        set_mode(0);
        emit_test(15, "EDGE", &s, s.n, s.n, NULL, 0xFFFFFFFFu);
        write_cases("cases_edge.bin", v, n);
        fprintf(g_list, "cases 15 %d\n", n);
        snprintf(path, sizeof path, "%s/edge_index.txt", g_out);
        FILE *f = fopen(path, "w");
        for (int i = 0; i < n; i++)
            fprintf(f, "word %3d %-5s fpscr %08X in %08X %08X %08X -> %08X\n", i, OPN[v[i].op], v[i].fpscr,
                    v[i].in[0], v[i].in[1], v[i].in[2], s.w[i]);
        fclose(f);
        free(s.w);
    }
    fclose(g_list);
    return 0;
}
