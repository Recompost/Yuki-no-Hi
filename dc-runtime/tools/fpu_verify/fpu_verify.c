/* fpu_verify.c -- long-running proof that the runtime's fast FIPR/FTRV/FSRRA
 * (runtime/include/sh4_fpu_fast.h) give the same bits as the vendored model
 * (third_party/sh4_fpu_approx/sh4_fpu_approx.h, unmodified).  test_helpers
 * (ctest) runs a reduced version of the same checks.
 *
 *   arr    the Booth array, exhaustively: sh4f_arr(rec, mul) - rec * mul
 *          depends only on rec mod 2^18 and mul mod 2^16 (sh4_fpu_fast.h;
 *          the same holds for the model's loop, whose rows sum to slo * mul - N
 *          and each lose their own low 16 bits), so all 2^34 pairs of low bits,
 *          each with random high bits, cover every input
 *   fsrra  all 2^32 inputs, RN and RZ
 *   dot    N random inner products (default 100M) in RN/RZ x DN 0/1, FIPR
 *          and FTRV operand layouts, normal / edge / special mixes
 *
 * The reference for dot is the model plus probe disc 3's correction (DN = 1,
 * a result that rounds up to 2^-126 at the denormal position is kept).
 *
 * Build (x64): clang-cl /O2 /I runtime/include /I third_party/sh4_fpu_approx
 *              tools/fpu_verify/fpu_verify.c
 * Run: fpu_verify [arr|fsrra|dot|all] [dot count in millions] [threads] */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "sh4_fpu_fast.h"

static int g_threads = 4;
static long long g_dot_n = 100000000LL;
static volatile LONG64 g_bad, g_count;

typedef struct { uint64_t s; } rng;
static uint64_t r64(rng *r) { uint64_t x = r->s; x ^= x << 13; x ^= x >> 7; x ^= x << 17; return r->s = x; }
static uint32_t r32(rng *r) { return (uint32_t)(r64(r) >> 21); }

static void report(const char *what, uint32_t a, uint32_t b, uint32_t c) {
    if (InterlockedIncrement64(&g_bad) <= 10) printf("  MISMATCH %s %08X %08X %08X\n", what, a, b, c);
}

/* ---- arr: thread t takes rec low bits r with r % threads == t */
static DWORD WINAPI arr_thread(void *p) {
    int t = (int)(intptr_t)p;
    rng R = {0x9E3779B97F4A7C15ull * (uint64_t)(t + 1)};
    long long cnt = 0;
    for (uint32_t r = (uint32_t)t; r < (1u << 18); r += (uint32_t)g_threads) {
        int64_t rec = (int64_t)r + ((int64_t)(r32(&R) & 0x3FF) - 512) * ((int64_t)1 << 18);   /* |rec| < 2^28 */
        for (uint32_t m = 0; m < 65536u; m++) {
            int64_t mul = (int64_t)m + ((int64_t)(r32(&R) & 0x3FF) - 512) * 65536;             /* |mul| < 2^25 */
            if (sh4f_arr(rec, mul) != sh4_fpu__arr(rec, mul)) report("arr", (uint32_t)rec, (uint32_t)mul, 0);
        }
        cnt += 65536;
    }
    InterlockedAdd64(&g_count, cnt);
    return 0;
}

/* ---- fsrra: all inputs */
static DWORD WINAPI fsrra_thread(void *p) {
    int t = (int)(intptr_t)p;
    long long cnt = 0;
    uint64_t lo = ((uint64_t)1 << 32) * (uint64_t)t / (uint64_t)g_threads, hi = ((uint64_t)1 << 32) * (uint64_t)(t + 1) / (uint64_t)g_threads;
    for (uint64_t x = lo; x < hi; x++) {
        uint32_t u = (uint32_t)x;
        for (int rz = 0; rz < 2; rz++)
            if (sh4f_fsrra(u, rz) != sh4ax_fsrra(u, rz)) report(rz ? "fsrra RZ" : "fsrra RN", u, sh4f_fsrra(u, rz), sh4ax_fsrra(u, rz));
        cnt += 2;
    }
    InterlockedAdd64(&g_count, cnt);
    return 0;
}

/* ---- dot */
static uint32_t hw_dot(const uint32_t *mul, int ms, const uint32_t *rec, int rs, int rz, int dn) {
    uint32_t cause, r = sh4_fipr__dot(mul, ms, rec, rs, rz, dn, &cause);
    if (dn && (r & 0x7FFFFFFFu) == 0) {
        uint32_t m2[4], r2[4];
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

static uint32_t man_of(rng *R) {
    switch (r32(R) & 7) {
    case 0: return 0;                                    /* power of two */
    case 1: return 0x7FFFFFu;                            /* all ones */
    case 2: return r32(R) & 0x7FF000u;                   /* short mantissa */
    case 3: return (r32(R) & 0x7FFFFFu) | 0x7F0000u;     /* near 2 */
    case 4: return r32(R) & 0x3FFu;                      /* near 1 */
    default: return r32(R) & 0x7FFFFFu;
    }
}

/* an operand: normal over the whole range, or near the edges, or special */
static uint32_t operand(rng *R, int kind) {
    uint32_t sign = r32(R) & 0x80000000u ? 0x80000000u : 0, man = man_of(R);
    switch (kind) {
    case 0: return sign | ((100u + r32(R) % 55u) << 23) | man;                 /* typical */
    case 1: return sign | ((1u + r32(R) % 254u) << 23) | man;                  /* any normal */
    case 2: return sign | ((r32(R) & 1 ? 1u + r32(R) % 45u : 210u + r32(R) % 45u) << 23) | man;   /* edges */
    default:
        switch (r32(R) % 10) {
        case 0: return sign;                                                    /* zero */
        case 1: return sign | (man ? man : 1u);                                 /* denormal */
        case 2: return sign | 0x7F800000u;                                      /* inf */
        case 3: return sign | 0x7F800000u | (r32(R) & 0x7FFFFFu ? r32(R) & 0x7FFFFFu : 1u);   /* NaN */
        default: return sign | ((1u + r32(R) % 254u) << 23) | man;
        }
    }
}

/* four products; some cases build cancellation (b_k = +-b_j, a_k ~ -a_j) or
 * equal exponents, sums near the normal-range edge, and overflow */
static void make_case(rng *R, uint32_t a[4], uint32_t b[4], int kind) {
    int k;
    for (k = 0; k < 4; k++) { a[k] = operand(R, kind); b[k] = operand(R, kind); }
    switch (r32(R) % 8) {
    case 0:                                          /* exact or near cancellation */
        a[1] = a[0] ^ 0x80000000u ^ (r32(R) & 3); b[1] = b[0] ^ (r32(R) & 1);
        break;
    case 1:                                          /* same exponents, mixed signs */
        for (k = 1; k < 4; k++) { a[k] = (a[k] & 0x807FFFFFu) | (a[0] & 0x7F800000u); b[k] = (b[k] & 0x807FFFFFu) | (b[0] & 0x7F800000u); }
        break;
    case 2: {                                        /* product exponent sums near 75 */
        for (k = 0; k < 4; k++) {
            int ea = 1 + (int)(r32(R) % 74), eb = 74 + (int)(r32(R) % 5) - ea;
            if (eb < 1) eb = 1;
            if (eb > 254) eb = 254;
            a[k] = (a[k] & 0x807FFFFFu) | ((uint32_t)ea << 23);
            b[k] = (b[k] & 0x807FFFFFu) | ((uint32_t)eb << 23);
        }
        break;
    }
    case 3: {                                        /* results near 2^-126 */
        for (k = 0; k < 4; k++) {
            int ea = 1 + (int)(r32(R) % 120), eb = 127 - 126 + 126 - ea + (int)(r32(R) % 5) - 2;
            if (eb < 1) eb = 1;
            a[k] = (a[k] & 0x807FFFFFu) | ((uint32_t)ea << 23);
            b[k] = (b[k] & 0x807FFFFFu) | ((uint32_t)eb << 23);
        }
        break;
    }
    case 4:                                          /* alignment distances 20..45 */
        a[1] = (a[1] & 0x807FFFFFu) | (((a[0] >> 23 & 0xFFu) > 50 ? (a[0] >> 23 & 0xFFu) - 20 - r32(R) % 26 : 1u) << 23);
        break;
    default: break;
    }
}

static int g_avx2;

/* FTRV of v by x through both forms (SSE2, and AVX2 when the CPU has it),
 * each with its own matrix cache, against the model row by row */
static long long check_ftrv(const uint32_t v[4], const uint32_t x[16], int rz, int dn, sh4f_mcache *mc, sh4f_mcache *mc2) {
    uint32_t out[4], out2[4], w;
    long long cnt = 0;
    sh4f_ftrv(v, x, rz, dn, mc, out);
    if (g_avx2) sh4f_ftrv_avx2(v, x, rz, dn, mc2, out2);
    for (int r = 0; r < 4; r++, cnt++) {
        w = hw_dot(v, 1, x + r, 4, rz, dn);
        if (out[r] != w) report("ftrv", v[r], out[r], w);
        if (g_avx2 && out2[r] != w) report("ftrv avx2", v[r], out2[r], w);
    }
    return cnt * (g_avx2 ? 2 : 1);
}

static DWORD WINAPI dot_thread(void *p) {
    int t = (int)(intptr_t)p;
    rng R = {0xD1B54A32D192ED03ull * (uint64_t)(t + 7)};
    long long n = g_dot_n / g_threads, cnt = 0;
    sh4f_mcache *mc = (sh4f_mcache *)calloc(2, sizeof(sh4f_mcache));
    for (long long i = 0; i < n; i++) {
        uint32_t a[4], b[4], x[16];
        int kind = (int)(i & 3);
        make_case(&R, a, b, kind);
        for (int k = 0; k < 16; k++) x[k] = operand(&R, kind);
        for (int k = 0; k < 4; k++) x[4 * k + (i >> 2 & 3)] = b[k];   /* one FTRV row = b */
        if ((i & 15) == 1)                                             /* zeros, as in real matrices and vectors */
            for (int k = 0; k < 20; k++) {
                uint32_t z = r32(&R) & 0x80000000u;
                if (r32(&R) % 4 == 0) { if (k < 16) x[k] = z; else a[k - 16] = z; }
            }
        for (int mode = 0; mode < 4; mode++) {
            int rz = mode & 1, dn = mode >> 1;
            uint32_t f = sh4f_dot(a, 1, b, 1, rz, dn), w = hw_dot(a, 1, b, 1, rz, dn);
            if (f != w) report("fipr", a[0], f, w);
            cnt++;
            if (g_avx2) {
                f = sh4f_fipr_avx2(a, b, rz, dn);
                if (f != w) report("fipr avx2", a[0], f, w);
                cnt++;
            }
            /* a new matrix (cache miss), the same one with another vector and
             * the first one again (hits) */
            cnt += check_ftrv(a, x, rz, dn, &mc[0], &mc[1]);
            if (mode == 0) {
                uint32_t v2[4];
                for (int k = 0; k < 4; k++) v2[k] = operand(&R, kind);
                cnt += check_ftrv(v2, x, rz, dn, &mc[0], &mc[1]);
                cnt += check_ftrv(a, x, rz, dn, &mc[0], &mc[1]);
            }
        }
    }
    free(mc);
    InterlockedAdd64(&g_count, cnt);
    return 0;
}

static void run(const char *name, LPTHREAD_START_ROUTINE fn) {
    HANDLE h[64];
    LARGE_INTEGER f, t0, t1;
    g_bad = g_count = 0;
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    for (int t = 0; t < g_threads; t++) h[t] = CreateThread(NULL, 0, fn, (void *)(intptr_t)t, 0, NULL);
    WaitForMultipleObjects((DWORD)g_threads, h, TRUE, INFINITE);
    QueryPerformanceCounter(&t1);
    printf("%-6s %lld compared, %lld mismatched (%.0f s)\n", name, (long long)g_count, (long long)g_bad,
           (double)(t1.QuadPart - t0.QuadPart) / f.QuadPart);
    fflush(stdout);
}

int main(int argc, char **argv) {
    const char *what = argc > 1 ? argv[1] : "all";
    long long bad = 0;
    if (argc > 2) g_dot_n = atoll(argv[2]) * 1000000LL;
    if (argc > 3) g_threads = atoi(argv[3]);
    if (g_threads < 1 || g_threads > 64) g_threads = 4;
    g_avx2 = sh4f_have_avx2();
    printf("AVX2 FTRV %s\n", g_avx2 ? "checked too" : "not available on this CPU");
    if (!strcmp(what, "arr") || !strcmp(what, "all")) { run("arr", arr_thread); bad += g_bad; }
    if (!strcmp(what, "fsrra") || !strcmp(what, "all")) { run("fsrra", fsrra_thread); bad += g_bad; }
    if (!strcmp(what, "dot") || !strcmp(what, "all")) { run("dot", dot_thread); bad += g_bad; }
    printf("%s\n", bad ? "FAIL" : "PASS");
    return bad ? 1 : 0;
}
