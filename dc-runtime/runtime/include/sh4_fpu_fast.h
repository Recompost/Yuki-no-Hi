/* sh4_fpu_fast.h -- fast, bit-identical forms of the SH-4 FIPR/FTRV/FSRRA
 * model in third_party/sh4_fpu_approx/sh4_fpu_approx.h (MIT, Copyright (c)
 * 2026 Stefanos Kornilios Mitsis Poiitidis; see that file and
 * THIRD_PARTY_NOTICES.md).  The datapath rules, ROM tables and special cases
 * are that model's; this file only reorganises the arithmetic for speed:
 *
 *  - sh4f_arr: the truncated Booth array as the exact product plus a
 *    correction from the low bits (SSE2, see below).  Same value as
 *    sh4_fpu__arr for every input: tools/fpu_verify checks all 2^34
 *    combinations of the bits the correction depends on.
 *  - sh4f_dot: sh4_fipr__dot with that array, values only (no FPSCR cause
 *    bits); four products at once when every operand is normal or zero,
 *    the general loop (sh4f_dot_any) otherwise.
 *  - sh4f_ftrv: four such inner products, with what depends on the matrix
 *    alone cached for the next FTRV with the same matrix.
 *  - sh4f_ftrv_avx2, sh4f_fipr_avx2: the same with AVX2 (two products per
 *    vector, the alignment and sums vectorised too), chosen at run time.
 *  - sh4f_fsrra: sh4_fsrra's cubic with that array.
 * The sums are rounded through a double holding them exactly (sh4f_round),
 * with sh4f_round_any for zero, below-normal and overflowing results.
 *
 * The runtime keeps no FPSCR cause/flag bits for any FPU instruction, so
 * only the values are modelled here.  FSCA is a table built from the model
 * at start-up (helpers.c).  Included by helpers.c (sh4_fipr, sh4_ftrv,
 * sh4_fsrra, out of line) and the tests only. */
#ifndef SH4_FPU_FAST_H
#define SH4_FPU_FAST_H

#include <stdint.h>
#include <string.h>
#include <emmintrin.h>
#include "sh4_approx.h"

#if defined(_MSC_VER) && !defined(__clang__)
#define SH4F_INLINE static __forceinline
#else
#define SH4F_INLINE static inline __attribute__((always_inline))
#endif
#if defined(__GNUC__) || defined(__clang__)
#define SH4F_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define SH4F_UNLIKELY(x) (x)
#endif

/* The truncated Booth array in closed form.  Row k of the model is
 * x_k * 4^k with x_k = d_k * mul - n_k (d_k the Booth digit, n_k = 1 when
 * d_k < 0: a negative row is a one's complement), and the rows sum to
 * slo * mul - N, N = sum n_k 4^k.  Flooring each row to a multiple of 2^16
 * removes its low 16 bits L_k, so
 *     arr = rec * mul - N - sum L_k + 2^16 ([m15 >= 2] - p16)
 * and everything after the exact product depends only on the low 18 bits of
 * rec and the low 16 bits of mul.  Rows 0-7 are done as eight 16-bit SSE2
 * lanes, where arithmetic is mod 2^16 as the low bits need; row 8 is a
 * multiple of 2^16 and only contributes its sign and bit 16. */
static const signed char sh4f_rowtab[256] = {
#define SH4F_T1(m) (-(((m) & 1) + (((m) >> 1) & 1) + (((m) >> 2) & 1) + (((m) >> 3) & 1) + (((m) >> 4) & 1) + \
                      (((m) >> 5) & 1) + (((m) >> 6) & 1) + (((m) >> 7) & 1)) + \
                    ((((m) & 1) + (((m) >> 1) & 1) + (((m) >> 2) & 1)) >= 2))
#define SH4F_T4(m) SH4F_T1(m), SH4F_T1((m) + 1), SH4F_T1((m) + 2), SH4F_T1((m) + 3)
#define SH4F_T16(m) SH4F_T4(m), SH4F_T4((m) + 4), SH4F_T4((m) + 8), SH4F_T4((m) + 12)
    SH4F_T16(0), SH4F_T16(16), SH4F_T16(32), SH4F_T16(48), SH4F_T16(64), SH4F_T16(80), SH4F_T16(96), SH4F_T16(112),
    SH4F_T16(128), SH4F_T16(144), SH4F_T16(160), SH4F_T16(176), SH4F_T16(192), SH4F_T16(208), SH4F_T16(224), SH4F_T16(240)
#undef SH4F_T16
#undef SH4F_T4
#undef SH4F_T1
};

/* Booth digits of a 9-bit window (bit 0 = the bit below the window's first
 * pair): four int16 digits, and sum (d_j < 0) 4^j */
#define SH4F_D(c, j) ((int)(((c) >> (2 * (j))) & 1) + (int)(((c) >> (2 * (j) + 1)) & 1) - 2 * (int)(((c) >> (2 * (j) + 2)) & 1))
#define SH4F_E(c) ((uint64_t)(uint16_t)SH4F_D(c, 0) | (uint64_t)(uint16_t)SH4F_D(c, 1) << 16 | \
                   (uint64_t)(uint16_t)SH4F_D(c, 2) << 32 | (uint64_t)(uint16_t)SH4F_D(c, 3) << 48)
#define SH4F_N(c) ((SH4F_D(c, 0) < 0) | (SH4F_D(c, 1) < 0) << 2 | (SH4F_D(c, 2) < 0) << 4 | (SH4F_D(c, 3) < 0) << 6)
#define SH4F_X8(M, c) M(c), M((c) + 1), M((c) + 2), M((c) + 3), M((c) + 4), M((c) + 5), M((c) + 6), M((c) + 7)
#define SH4F_X64(M, c) SH4F_X8(M, c), SH4F_X8(M, (c) + 8), SH4F_X8(M, (c) + 16), SH4F_X8(M, (c) + 24), \
                       SH4F_X8(M, (c) + 32), SH4F_X8(M, (c) + 40), SH4F_X8(M, (c) + 48), SH4F_X8(M, (c) + 56)
#define SH4F_X512(M, c) SH4F_X64(M, c), SH4F_X64(M, (c) + 64), SH4F_X64(M, (c) + 128), SH4F_X64(M, (c) + 192), \
                        SH4F_X64(M, (c) + 256), SH4F_X64(M, (c) + 320), SH4F_X64(M, (c) + 384), SH4F_X64(M, (c) + 448)
static const uint64_t sh4f_dtab[512] = { SH4F_X512(SH4F_E, 0) };
static const uint8_t sh4f_ntab[512] = { SH4F_X512(SH4F_N, 0) };
/* the upper window, bits 8..18 (digits 4..8): N of digits 4..8 / 4^4 in bits
 * 0-9, n_8 in bit 10, d_8 odd in bit 11 */
#define SH4F_H(c) (uint16_t)(SH4F_N(c) | (SH4F_D(c, 4) < 0) << 8 | (SH4F_D(c, 4) < 0) << 10 | (SH4F_D(c, 4) & 1) << 11)
static const uint16_t sh4f_htab[2048] = { SH4F_X512(SH4F_H, 0), SH4F_X512(SH4F_H, 512), SH4F_X512(SH4F_H, 1024),
                                          SH4F_X512(SH4F_H, 1536) };
#undef SH4F_H
#undef SH4F_X512
#undef SH4F_X64
#undef SH4F_X8
#undef SH4F_N
#undef SH4F_E
#undef SH4F_D

SH4F_INLINE int64_t sh4f_arr(int64_t rec, int64_t mul) {
    uint32_t bits = ((uint32_t)rec & 0x3FFFFu) << 1;            /* bit -1 = 0 */
    uint32_t m = (uint32_t)mul, lo = bits & 511u, hi = (bits >> 8) & 511u;
    /* lanes 0-3: digits 0-3 from bits 0..8; lanes 4-7: digits 4-7 from bits 8..16 */
    __m128i d = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i *)&sh4f_dtab[lo]),
                                   _mm_loadl_epi64((const __m128i *)&sh4f_dtab[hi]));
    __m128i nm, x, row, pv, h;
    int mask, H, k;
    uint32_t aux, x8;
    nm = _mm_srai_epi16(d, 15);                                   /* -n_k */
    x = _mm_add_epi16(_mm_mullo_epi16(d, _mm_set1_epi16((short)m)), nm);
    row = _mm_mullo_epi16(x, _mm_set_epi16(16384, 4096, 1024, 256, 64, 16, 4, 1));          /* L_k */
    pv = _mm_mullo_epi16(x, _mm_set_epi16(8192, 2048, 0, 0, 0, 0, 0, 0));                  /* bit 16 of rows 6, 7 */
    mask = _mm_movemask_epi8(_mm_packs_epi16(row, pv));
    /* sum L_k with the L_k read signed; the 2^16 per negative lane is in sh4f_rowtab */
    h = _mm_madd_epi16(row, _mm_set1_epi16(1));
    h = _mm_add_epi32(h, _mm_shuffle_epi32(h, 0x4E));
    h = _mm_add_epi32(h, _mm_shuffle_epi32(h, 0xB1));
    H = _mm_cvtsi128_si32(h);
    aux = sh4f_htab[bits >> 8];
    x8 = ((aux >> 11) & m) ^ (aux >> 10);                         /* bit 16 of row 8 (bit 0) */
    k = sh4f_rowtab[mask & 0xFF] - (int)((((uint32_t)mask >> 14) ^ ((uint32_t)mask >> 15) ^ x8) & 1u);
    return rec * mul - H - (int64_t)(sh4f_ntab[lo] + ((aux & 1023u) << 8)) + (int64_t)k * 65536;
}

/* the single rounding of the exact sum S (any sign) of products aligned to
 * the exponent emax; S = 0 gives +0 */
static uint32_t sh4f_round_any(int64_t S, int emax, int round_to_zero, int dn) {
    int top, sh, e;
    int64_t q;
    uint32_t sign;
    if (!S) return 0u;
    sign = (uint32_t)((uint64_t)S >> 63);
    S = S < 0 ? -S : S;
#if defined(_MSC_VER) && !defined(__clang__)
    { unsigned long idx; _BitScanReverse64(&idx, (unsigned long long)S); top = (int)idx; }
#else
    top = 63 - __builtin_clzll((unsigned long long)S);
#endif
    e = top + emax - 280 + 127;
    sh = top - 23;
    /* below the normal range: rounded once at the denormal position, with
     * DN = 1 too; DN = 1 then flushes a result that stays denormal, but
     * one that rounds up to 2^-126 is kept (hardware, probe disc 3: FTRV
     * row 3F7FFFFF * 00800000 -> 00800000 in RN; the vendored model
     * flushes it to 0) */
    if (e < 1) sh += 1 - e;
    if (sh >= 62) q = 0;
    else if (sh > 0) {
        int64_t r = S & (((int64_t)1 << sh) - 1), h = (int64_t)1 << (sh - 1);
        q = S >> sh;
        if (!round_to_zero) q += (r > h) | ((r == h) & (q & 1));
    } else q = S * ((int64_t)1 << (-sh));
    if (e < 1) return (sign << 31) | (!dn || (q >> 23) ? (uint32_t)q : 0u);
    if (q >> 24) { q >>= 1; e++; }
    if (e < 1) return sign << 31;
    if (e >= 255) return (sign << 31) | (round_to_zero ? 0x7F7FFFFFu : 0x7F800000u);
    return (sign << 31) | ((uint32_t)e << 23) | ((uint32_t)q & 0x7FFFFFu);
}

/* the same for a result in the normal range, through the double holding S
 * exactly (|S| < 2^31): its fraction rounded to 23 bits by integer
 * arithmetic on the bits (to nearest even: add 2^28 - 1 + the kept lsb;
 * toward zero: drop), the exponent rebiased to emax's; the rest (zero,
 * below the normal range, overflow) as above */
SH4F_INLINE uint32_t sh4f_round(int64_t S, int emax, int round_to_zero, int dn) {
    double v = (double)S;
    uint64_t u, r;
    int fe;
    memcpy(&u, &v, 8);
    fe = (int)((u >> 52) & 0x7FFu) - 1023 + emax - 280 + 127;   /* float exponent before rounding */
    if (S == 0) return 0u;                                      /* an exact zero sum is +0 */
    if (SH4F_UNLIKELY(fe < 1 || fe > 254)) return sh4f_round_any(S, emax, round_to_zero, dn);
    r = ((uint64_t)fe << 52) | (u & 0xFFFFFFFFFFFFFull);
    if (!round_to_zero) r += 0x0FFFFFFFull + ((r >> 29) & 1u);
    r >>= 29;
    if (SH4F_UNLIKELY(r >= 0x7F800000u)) return sh4f_round_any(S, emax, round_to_zero, dn);
    return (uint32_t)(u >> 63 << 31) | (uint32_t)r;
}

/* sh4_fipr__dot (values only), any operands: mul[0], mul[ms], .. are the
 * multiplicands (FIPR: FVm; FTRV: the vector), rec[0], rec[rs], .. the
 * Booth-recoded operands (FIPR: FVn; FTRV: a matrix row). */
static uint32_t sh4f_dot_any(const uint32_t *mul, int ms, const uint32_t *rec, int rs,
                             int round_to_zero, int dn) {
    int nan = 0, pinf = 0, ninf = 0, n = 0, i, emax = 0;
    int sign0 = (int)(((mul[0] ^ rec[0]) >> 31) & 1u);
    int psign[4], pexp[4];
    int64_t pval[4], S = 0;
    for (i = 0; i < 4; i++) {
        uint32_t a = mul[i * ms], b = rec[i * rs], fa = a & 0x7FFFFFu, fb = b & 0x7FFFFFu;
        int ea = (int)((a >> 23) & 0xFFu), eb = (int)((b >> 23) & 0xFFu);
        int neg = (int)(((a ^ b) >> 31) & 1u);
        if ((unsigned)(ea - 1) < 254u && (unsigned)(eb - 1) < 254u) {     /* both normal */
            fa |= 0x800000u; fb |= 0x800000u;
        } else {
            int za = ea == 0 && (dn || fa == 0), zb = eb == 0 && (dn || fb == 0);
            int ia = ea == 255 && fa == 0, ib = eb == 255 && fb == 0;
            int na = ea == 255 && fa != 0, nb = eb == 255 && fb != 0;
            if (na || nb) { nan = 1; continue; }
            if ((ia && zb) || (ib && za)) { nan = 1; continue; }
            if (ia || ib) { if (neg) ninf++; else pinf++; continue; }
            if (za || zb) continue;
            if (!ea) ea = 1; else fa |= 0x800000u;
            if (!eb) eb = 1; else fb |= 0x800000u;
        }
        if (ea + eb <= 75) continue;
        {
            int64_t p = (sh4f_arr((int64_t)fb, (int64_t)fa) + ((int64_t)1 << 19)) >> 20;
            if (!p) continue;
            psign[n] = neg; pexp[n] = ea + eb; pval[n] = p; n++;
        }
    }
    if (pinf && ninf) nan = 1;
    if (nan) return 0x7FBFFFFFu;
    if (pinf + ninf >= 2) return sign0 ? 0xFF800000u : 0x7F800000u;
    if (pinf) return 0x7F800000u;
    if (ninf) return 0xFF800000u;
    for (i = 0; i < n; i++) if (pexp[i] > emax) emax = pexp[i];
    for (i = 0; i < n; i++) {
        int d = emax - pexp[i];
        int64_t x = d >= 40 ? 0 : (pval[i] >> d);
        S += psign[i] ? -x : x;
    }
    return sh4f_round(S, emax, round_to_zero, dn);
}

/* What sh4f_arr needs of a recoded operand, for the batched forms below:
 * its digits 0-7 (d) and their -n_k (nm), -N with N = sum n_k 4^k over
 * digits 0-8 (nc), and digit 8's sign (bit 0) and oddness (bit 1) (a8). */
typedef struct {
    __m128i d, nm;
    int64_t nc;
    uint32_t a8;
} sh4f_recinfo;

SH4F_INLINE void sh4f_recode(uint32_t rec, sh4f_recinfo *ri) {
    uint32_t b = (rec & 0x3FFFFu) << 1, aux = sh4f_htab[b >> 8];    /* bit -1 = 0 */
    ri->d = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i *)&sh4f_dtab[b & 511u]),
                               _mm_loadl_epi64((const __m128i *)&sh4f_dtab[(b >> 8) & 511u]));
    ri->nm = _mm_srai_epi16(ri->d, 15);
    ri->nc = -(int64_t)(sh4f_ntab[b & 511u] + ((aux & 1023u) << 8));
    ri->a8 = (aux >> 10) & 3u;
}

/* The product registers (arr + 2^19) >> 20 of four operand pairs at once:
 * sh4f_arr four times, with the lane sums, sign masks and row-6/7 bit-16
 * masks of the four gathered into a few instructions.  rec[j], mul[j]:
 * mantissas with the hidden bit; mb[j] = mul[j] in every 16-bit lane. */
SH4F_INLINE void sh4f_prod4(const sh4f_recinfo *const ri[4], const uint32_t rec[4], const uint32_t mul[4],
                            const __m128i mb[4], int64_t p[4]) {
    const __m128i pow4 = _mm_set_epi16(16384, 4096, 1024, 256, 64, 16, 4, 1);
    const __m128i pvc = _mm_set_epi16(8192, 2048, 0, 0, 0, 0, 0, 0);
    const __m128i one = _mm_set1_epi16(1);
    __m128i row[4], pv[4], h[4], t0, t1, u;
    int32_t H[4];
    int j, mk[4], mpv;
    for (j = 0; j < 4; j++) {
        __m128i x = _mm_add_epi16(_mm_mullo_epi16(ri[j]->d, mb[j]), ri[j]->nm);
        row[j] = _mm_mullo_epi16(x, pow4);                      /* L_k */
        pv[j] = _mm_mullo_epi16(x, pvc);                        /* bit 16 of rows 6, 7 at bit 15 */
        h[j] = _mm_madd_epi16(row[j], one);
    }
    mk[0] = _mm_movemask_epi8(_mm_packs_epi16(row[0], row[1]));
    mk[2] = _mm_movemask_epi8(_mm_packs_epi16(row[2], row[3]));
    mk[1] = mk[0] >> 8; mk[0] &= 0xFF;
    mk[3] = mk[2] >> 8; mk[2] &= 0xFF;
    /* lanes 6,7 of product j to lanes 6-2j, 7-2j; then bit 6-2j = their parity */
    u = _mm_or_si128(_mm_or_si128(pv[0], _mm_srli_si128(pv[1], 4)),
                     _mm_or_si128(_mm_srli_si128(pv[2], 8), _mm_srli_si128(pv[3], 12)));
    mpv = _mm_movemask_epi8(_mm_packs_epi16(u, u));
    mpv ^= mpv >> 1;
    /* the four lane sums */
    t0 = _mm_add_epi32(_mm_unpacklo_epi32(h[0], h[1]), _mm_unpackhi_epi32(h[0], h[1]));
    t1 = _mm_add_epi32(_mm_unpacklo_epi32(h[2], h[3]), _mm_unpackhi_epi32(h[2], h[3]));
    u = _mm_add_epi32(_mm_unpacklo_epi64(t0, t1), _mm_unpackhi_epi64(t0, t1));
    _mm_storeu_si128((__m128i *)H, u);
    for (j = 0; j < 4; j++) {
        uint32_t a8 = ri[j]->a8;
        uint32_t x8 = ((a8 >> 1) & mul[j]) ^ a8;                /* bit 16 of row 8 (bit 0) */
        int k = sh4f_rowtab[mk[j]] - (int)((((uint32_t)mpv >> (6 - 2 * j)) ^ x8) & 1u);
        p[j] = ((int64_t)rec[j] * (int64_t)mul[j] - H[j] + ri[j]->nc + (int64_t)k * 65536 + ((int64_t)1 << 19)) >> 20;
    }
}

/* the aligned exact sum of four products (sign, exponent sum, product
 * register) and its rounding.  e[j] = 0 for a dropped product: a zero
 * operand, or exponent sum <= 75 (value 0, so it neither counts for emax nor
 * adds); a product of normal operands is never 0; p < 2^28, so a shift by
 * 28..63 gives the model's 0 for d >= 40 */
SH4F_INLINE uint32_t sh4f_sum4(const int64_t p[4], const int e[4], uint32_t negmask, int round_to_zero, int dn) {
    int64_t S = 0;
    int emax = 0, j;
    for (j = 0; j < 4; j++) emax = e[j] > emax ? e[j] : emax;
    for (j = 0; j < 4; j++) {
        int d = emax - e[j];
        int64_t x = e[j] ? p[j] >> (d > 63 ? 63 : d) : 0;
        S += (negmask >> j) & 1u ? -x : x;                      /* aligned as a magnitude */
    }
    return sh4f_round(S, emax, round_to_zero, dn);
}

/* operand classes for the fast forms: normal, or a zero (with DN = 1 a
 * denormal is a zero too); anything else (inf, NaN, a DN = 0 denormal) goes
 * to sh4f_dot_any */
#define SH4F_FAST_OK(x, dn) ((((x) >> 23) & 0xFFu) != 0xFFu && ((((x) >> 23) & 0xFFu) != 0 || ((x) & 0x7FFFFFu) == 0 || (dn)))
#define SH4F_MAN(x) (((x) & 0x7FFFFFu) | 0x800000u)
#define SH4F_EXP(x) ((int)(((x) >> 23) & 0xFFu))
/* exponent sum of a product, 0 if dropped */
#define SH4F_ESUM(ea, eb) ((ea) && (eb) && (ea) + (eb) > 75 ? (ea) + (eb) : 0)

/* sh4_fipr__dot (values only) */
SH4F_INLINE uint32_t sh4f_dot(const uint32_t *mul, int ms, const uint32_t *rec, int rs,
                              int round_to_zero, int dn) {
    uint32_t a[4], b[4], fa[4], fb[4], neg = 0;
    sh4f_recinfo ri[4];
    const sh4f_recinfo *rp[4];
    __m128i mb[4];
    int64_t p[4];
    int e[4], j, ok = 1;
    for (j = 0; j < 4; j++) {
        a[j] = mul[j * ms]; b[j] = rec[j * rs];
        ok &= SH4F_FAST_OK(a[j], dn) & SH4F_FAST_OK(b[j], dn);
    }
    if (!ok) return sh4f_dot_any(mul, ms, rec, rs, round_to_zero, dn);
    for (j = 0; j < 4; j++) {
        fa[j] = SH4F_MAN(a[j]); fb[j] = SH4F_MAN(b[j]);
        mb[j] = _mm_set1_epi16((short)fa[j]);
        sh4f_recode(fb[j], &ri[j]);
        rp[j] = &ri[j];
        e[j] = SH4F_ESUM(SH4F_EXP(a[j]), SH4F_EXP(b[j]));
        neg |= ((a[j] ^ b[j]) >> 31) << j;
    }
    sh4f_prod4(rp, fb, fa, mb, p);
    return sh4f_sum4(p, e, neg, round_to_zero, dn);
}

/* FTRV: out[i] = the inner product of v with matrix row i (x[i], x[4 + i],
 * x[8 + i], x[12 + i]; the matrix elements are the recoded operands).  What
 * depends on the matrix alone is kept in *mc and reused while the matrix is
 * unchanged (games transform many vectors by one matrix).  The AVX2 form
 * (sh4f_ftrv_avx2) uses the a* fields, laid out for 8 products per vector:
 * group q = columns 2q, 2q+1; lane l = row l & 3, column 2q + (l >> 2). */
typedef struct {
    uint32_t key[16];
    int valid, special, denormal;     /* any inf/NaN; any denormal element */
    sh4f_recinfo ri[16];
    uint32_t man[16];
    int exp[16];
    int16_t ad[8][16], anm[8][16];    /* [4q + i]: row i, columns 2q (lanes 0-7), 2q+1 (8-15) */
    uint32_t arec[2][8], aa8[2][8];
    int32_t anc[2][8], aexp[2][8], asgn[2][8];
} sh4f_mcache;

static void sh4f_mcache_fill(sh4f_mcache *mc, const uint32_t x[16]) {
    int k, q, l, sp = 0, dnm = 0;
    for (k = 0; k < 16; k++) {
        uint32_t ex = (x[k] >> 23) & 0xFFu;
        mc->key[k] = x[k];
        sp |= ex == 0xFFu;
        dnm |= ex == 0 && (x[k] & 0x7FFFFFu) != 0;
        mc->man[k] = SH4F_MAN(x[k]);
        mc->exp[k] = SH4F_EXP(x[k]);
        sh4f_recode(mc->man[k], &mc->ri[k]);
    }
    for (q = 0; q < 2; q++)
        for (l = 0; l < 8; l++) {
            int i = l & 3, j = 2 * q + (l >> 2);
            k = 4 * j + i;
            _mm_storeu_si128((__m128i *)&mc->ad[4 * q + i][(l >> 2) * 8], mc->ri[k].d);
            _mm_storeu_si128((__m128i *)&mc->anm[4 * q + i][(l >> 2) * 8], mc->ri[k].nm);
            mc->arec[q][l] = mc->man[k];
            mc->aa8[q][l] = mc->ri[k].a8;
            mc->anc[q][l] = (int32_t)mc->ri[k].nc;
            mc->aexp[q][l] = mc->exp[k];
            mc->asgn[q][l] = -(int32_t)(x[k] >> 31);
        }
    mc->special = sp;
    mc->denormal = dnm;
    mc->valid = 1;
}

SH4F_INLINE int sh4f_mcache_hit(const sh4f_mcache *mc, const uint32_t x[16]) {
    __m128i eq = _mm_and_si128(
        _mm_and_si128(_mm_cmpeq_epi32(_mm_loadu_si128((const __m128i *)x), _mm_loadu_si128((const __m128i *)mc->key)),
                      _mm_cmpeq_epi32(_mm_loadu_si128((const __m128i *)x + 1), _mm_loadu_si128((const __m128i *)mc->key + 1))),
        _mm_and_si128(_mm_cmpeq_epi32(_mm_loadu_si128((const __m128i *)x + 2), _mm_loadu_si128((const __m128i *)mc->key + 2)),
                      _mm_cmpeq_epi32(_mm_loadu_si128((const __m128i *)x + 3), _mm_loadu_si128((const __m128i *)mc->key + 3))));
    return _mm_movemask_epi8(eq) == 0xFFFF && mc->valid;
}

/* the cached matrix and v allow the fast forms */
SH4F_INLINE int sh4f_ftrv_fast_ok(const sh4f_mcache *mc, const uint32_t v[4], int dn) {
    return !mc->special && (dn || !mc->denormal) &&
           SH4F_FAST_OK(v[0], dn) & SH4F_FAST_OK(v[1], dn) & SH4F_FAST_OK(v[2], dn) & SH4F_FAST_OK(v[3], dn);
}

SH4F_INLINE void sh4f_ftrv(const uint32_t v[4], const uint32_t x[16], int round_to_zero, int dn,
                           sh4f_mcache *mc, uint32_t out[4]) {
    uint32_t fa[4], fb[4], neg, vs = 0;
    const sh4f_recinfo *rp[4];
    __m128i mb[4];
    int64_t p[4];
    int e[4], i, j;
    if (!sh4f_mcache_hit(mc, x)) sh4f_mcache_fill(mc, x);
    if (!sh4f_ftrv_fast_ok(mc, v, dn)) {
        for (i = 0; i < 4; i++) out[i] = sh4f_dot_any(v, 1, x + i, 4, round_to_zero, dn);
        return;
    }
    for (j = 0; j < 4; j++) {
        fa[j] = SH4F_MAN(v[j]);
        mb[j] = _mm_set1_epi16((short)fa[j]);
        vs |= (v[j] >> 31) << j;
    }
    for (i = 0; i < 4; i++) {
        neg = vs;
        for (j = 0; j < 4; j++) {
            int k = 4 * j + i;
            rp[j] = &mc->ri[k];
            fb[j] = mc->man[k];
            e[j] = SH4F_ESUM(SH4F_EXP(v[j]), mc->exp[k]);
            neg ^= (mc->key[k] >> 31) << j;
        }
        sh4f_prod4(rp, fb, fa, mb, p);
        out[i] = sh4f_sum4(p, e, neg, round_to_zero, dn);
    }
}

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#if defined(__clang__) || defined(__GNUC__)
#define SH4F_AVX2 __attribute__((target("avx2")))
#else
#define SH4F_AVX2
#endif
/* FTRV with AVX2, the same values as sh4f_ftrv: the 16 products as two
 * groups of 8 (Booth rows in 16-bit lanes, two products per vector; the
 * product registers, alignment and sums in 32-bit lanes), the four
 * roundings together through doubles.  A row whose sum is 0 or leaves the
 * normal range is rounded by sh4f_round_any.  Call only on a CPU with AVX2
 * (sh4f_have_avx2). */
static SH4F_AVX2 void sh4f_ftrv_avx2(const uint32_t v[4], const uint32_t x[16], int round_to_zero, int dn,
                                      sh4f_mcache *mc, uint32_t out[4]) {
    const __m256i pow4 = _mm256_setr_epi16(1, 4, 16, 64, 256, 1024, 4096, 16384, 1, 4, 16, 64, 256, 1024, 4096, 16384);
    const __m256i pvc = _mm256_setr_epi16(0, 0, 0, 0, 0, 0, 2048, 8192, 0, 0, 0, 0, 0, 0, 2048, 8192);
    const __m256i one16 = _mm256_set1_epi16(1);
    const __m256i wb = _mm256_setr_epi16(1, 1, 1, 0, 0, 0, 256, 256, 1, 1, 1, 0, 0, 0, 256, 256);
    const __m256i one32 = _mm256_set1_epi32(1);
    __m256i P[2], E[2], NEG[2], emax, S;
    int q, i, bad;
    if (!sh4f_mcache_hit(mc, x)) sh4f_mcache_fill(mc, x);
    if (!sh4f_ftrv_fast_ok(mc, v, dn)) {
        for (i = 0; i < 4; i++) out[i] = sh4f_dot_any(v, 1, x + i, 4, round_to_zero, dn);
        return;
    }
    for (q = 0; q < 2; q++) {
        uint32_t m0 = SH4F_MAN(v[2 * q]), m1 = SH4F_MAN(v[2 * q + 1]);
        int e0 = SH4F_EXP(v[2 * q]), e1 = SH4F_EXP(v[2 * q + 1]);
        __m256i mb = _mm256_setr_m128i(_mm_set1_epi16((short)m0), _mm_set1_epi16((short)m1));
        __m256i mul = _mm256_setr_epi32((int)m0, (int)m0, (int)m0, (int)m0, (int)m1, (int)m1, (int)m1, (int)m1);
        __m256i ev = _mm256_setr_epi32(e0, e0, e0, e0, e1, e1, e1, e1);
        __m256i sv = _mm256_setr_epi32(-(int)(v[2 * q] >> 31), -(int)(v[2 * q] >> 31), -(int)(v[2 * q] >> 31),
                                       -(int)(v[2 * q] >> 31), -(int)(v[2 * q + 1] >> 31), -(int)(v[2 * q + 1] >> 31),
                                       -(int)(v[2 * q + 1] >> 31), -(int)(v[2 * q + 1] >> 31));
        __m256i A[4], B[4], As, Bs, rec, a8, ex, es, drop, C, x8, par, lo, hi;
        for (i = 0; i < 4; i++) {
            __m256i d = _mm256_loadu_si256((const __m256i *)mc->ad[4 * q + i]);
            __m256i xx = _mm256_add_epi16(_mm256_mullo_epi16(d, mb), _mm256_loadu_si256((const __m256i *)mc->anm[4 * q + i]));
            __m256i row = _mm256_mullo_epi16(xx, pow4);                 /* L_k */
            __m256i pv = _mm256_srli_epi16(_mm256_mullo_epi16(xx, pvc), 15);   /* bit 16 of rows 6, 7 */
            __m256i sg = _mm256_srli_epi16(row, 15);
            /* sum of the L_k unsigned; count of rows 0-2 with bit 15 + 256 * (bits 16 of rows 6, 7) */
            A[i] = _mm256_add_epi32(_mm256_madd_epi16(row, one16), _mm256_slli_epi32(_mm256_madd_epi16(sg, one16), 16));
            B[i] = _mm256_madd_epi16(_mm256_blend_epi16(sg, pv, 0xC0), wb);
        }
        As = _mm256_hadd_epi32(_mm256_hadd_epi32(A[0], A[1]), _mm256_hadd_epi32(A[2], A[3]));
        Bs = _mm256_hadd_epi32(_mm256_hadd_epi32(B[0], B[1]), _mm256_hadd_epi32(B[2], B[3]));
        rec = _mm256_loadu_si256((const __m256i *)mc->arec[q]);
        a8 = _mm256_loadu_si256((const __m256i *)mc->aa8[q]);
        /* bit 16 of row 8 (bit 0), its parity with rows 6 and 7; majority of rows 0-2 */
        x8 = _mm256_xor_si256(_mm256_and_si256(_mm256_srli_epi32(a8, 1), mul), a8);
        par = _mm256_and_si256(_mm256_xor_si256(_mm256_srli_epi32(Bs, 8), x8), one32);
        C = _mm256_sub_epi32(_mm256_loadu_si256((const __m256i *)mc->anc[q]), As);
        C = _mm256_add_epi32(C, _mm256_slli_epi32(_mm256_sub_epi32(_mm256_and_si256(_mm256_srli_epi32(Bs, 1), one32), par), 16));
        /* p = (rec * mul + C + 2^19) >> 20 in 64 bits, back to 32 */
        lo = _mm256_add_epi64(_mm256_mul_epu32(_mm256_cvtepu32_epi64(_mm256_castsi256_si128(rec)),
                                               _mm256_cvtepu32_epi64(_mm256_castsi256_si128(mul))),
                              _mm256_cvtepi32_epi64(_mm256_castsi256_si128(C)));
        hi = _mm256_add_epi64(_mm256_mul_epu32(_mm256_cvtepu32_epi64(_mm256_extracti128_si256(rec, 1)),
                                               _mm256_cvtepu32_epi64(_mm256_extracti128_si256(mul, 1))),
                              _mm256_cvtepi32_epi64(_mm256_extracti128_si256(C, 1)));
        lo = _mm256_srli_epi64(_mm256_add_epi64(lo, _mm256_set1_epi64x((int64_t)1 << 19)), 20);
        hi = _mm256_srli_epi64(_mm256_add_epi64(hi, _mm256_set1_epi64x((int64_t)1 << 19)), 20);
        lo = _mm256_permutevar8x32_epi32(lo, _mm256_setr_epi32(0, 2, 4, 6, 0, 2, 4, 6));
        hi = _mm256_permutevar8x32_epi32(hi, _mm256_setr_epi32(0, 2, 4, 6, 0, 2, 4, 6));
        P[q] = _mm256_inserti128_si256(lo, _mm256_castsi256_si128(hi), 1);
        /* exponent sums; dropped products (a zero operand, sum <= 75) get 0 */
        ex = _mm256_loadu_si256((const __m256i *)mc->aexp[q]);
        es = _mm256_add_epi32(ev, ex);
        drop = _mm256_or_si256(_mm256_or_si256(_mm256_cmpeq_epi32(ev, _mm256_setzero_si256()),
                                               _mm256_cmpeq_epi32(ex, _mm256_setzero_si256())),
                               _mm256_cmpgt_epi32(_mm256_set1_epi32(76), es));
        E[q] = _mm256_andnot_si256(drop, es);
        P[q] = _mm256_andnot_si256(drop, P[q]);
        NEG[q] = _mm256_xor_si256(sv, _mm256_loadu_si256((const __m256i *)mc->asgn[q]));
    }
    /* per row: emax over the four columns, align (a shift by 32 or more gives 0), sum */
    emax = _mm256_max_epi32(E[0], E[1]);
    emax = _mm256_max_epi32(emax, _mm256_permute2x128_si256(emax, emax, 1));
    S = _mm256_setzero_si256();
    for (q = 0; q < 2; q++) {
        __m256i t = _mm256_srlv_epi32(P[q], _mm256_sub_epi32(emax, E[q]));
        S = _mm256_add_epi32(S, _mm256_sub_epi32(_mm256_xor_si256(t, NEG[q]), NEG[q]));
    }
    S = _mm256_add_epi32(S, _mm256_permute2x128_si256(S, S, 1));
    {
        /* the rounding of sh4f_round, four rows at once */
        __m128i s4 = _mm256_castsi256_si128(S), em4 = _mm256_castsi256_si128(emax), res;
        __m256i u = _mm256_castpd_si256(_mm256_cvtepi32_pd(s4));
        __m256i fe = _mm256_add_epi64(_mm256_and_si256(_mm256_srli_epi64(u, 52), _mm256_set1_epi64x(0x7FF)),
                                      _mm256_sub_epi64(_mm256_cvtepi32_epi64(em4), _mm256_set1_epi64x(1023 + 280 - 127)));
        __m256i r = _mm256_or_si256(_mm256_slli_epi64(fe, 52), _mm256_and_si256(u, _mm256_set1_epi64x(0xFFFFFFFFFFFFFll)));
        __m256i badv;
        if (!round_to_zero)
            r = _mm256_add_epi64(r, _mm256_add_epi64(_mm256_set1_epi64x(0x0FFFFFFF),
                                                     _mm256_and_si256(_mm256_srli_epi64(r, 29), _mm256_set1_epi64x(1))));
        r = _mm256_srli_epi64(r, 29);
        /* an exact zero sum is +0; exponent outside 1..254 before rounding
         * or overflow after: sh4f_round_any */
        __m256i zero = _mm256_cvtepi32_epi64(_mm_cmpeq_epi32(s4, _mm_setzero_si128()));
        badv = _mm256_or_si256(_mm256_cmpgt_epi64(_mm256_set1_epi64x(1), fe), _mm256_cmpgt_epi64(fe, _mm256_set1_epi64x(254)));
        badv = _mm256_andnot_si256(zero, _mm256_or_si256(badv, _mm256_cmpgt_epi64(r, _mm256_set1_epi64x(0x7F7FFFFF))));
        r = _mm256_andnot_si256(zero, _mm256_or_si256(r, _mm256_slli_epi64(_mm256_srli_epi64(u, 63), 31)));
        res = _mm256_castsi256_si128(_mm256_permutevar8x32_epi32(r, _mm256_setr_epi32(0, 2, 4, 6, 0, 2, 4, 6)));
        _mm_storeu_si128((__m128i *)out, res);
        bad = _mm256_movemask_pd(_mm256_castsi256_pd(badv));
        if (SH4F_UNLIKELY(bad)) {
            int32_t sv4[4], ev4[4];
            _mm_storeu_si128((__m128i *)sv4, s4);
            _mm_storeu_si128((__m128i *)ev4, em4);
            for (i = 0; i < 4; i++)
                if ((bad >> i) & 1) out[i] = sh4f_round_any(sv4[i], ev4[i], round_to_zero, dn);
        }
    }
}
/* FIPR (sh4f_dot on contiguous operands: mul = a, rec = b) with AVX2: the
 * four products two per vector as in sh4f_ftrv_avx2, the tail in 32-bit
 * lanes, the sum's rounding by sh4f_round */
static SH4F_AVX2 uint32_t sh4f_fipr_avx2(const uint32_t a[4], const uint32_t b[4], int round_to_zero, int dn) {
    const __m256i pow4 = _mm256_setr_epi16(1, 4, 16, 64, 256, 1024, 4096, 16384, 1, 4, 16, 64, 256, 1024, 4096, 16384);
    const __m256i pvc = _mm256_setr_epi16(0, 0, 0, 0, 0, 0, 2048, 8192, 0, 0, 0, 0, 0, 0, 2048, 8192);
    const __m256i one16 = _mm256_set1_epi16(1);
    const __m256i wb = _mm256_setr_epi16(1, 1, 1, 0, 0, 0, 256, 256, 1, 1, 1, 0, 0, 0, 256, 256);
    const __m128i one32 = _mm_set1_epi32(1), m255 = _mm_set1_epi32(255);
    __m128i va = _mm_loadu_si128((const __m128i *)a), vb = _mm_loadu_si128((const __m128i *)b);
    __m128i ea = _mm_and_si128(_mm_srli_epi32(va, 23), m255), eb = _mm_and_si128(_mm_srli_epi32(vb, 23), m255);
    __m128i fa = _mm_or_si128(_mm_and_si128(va, _mm_set1_epi32(0x7FFFFF)), _mm_set1_epi32(0x800000));
    __m128i fb = _mm_or_si128(_mm_and_si128(vb, _mm_set1_epi32(0x7FFFFF)), _mm_set1_epi32(0x800000));
    __m128i nc, a8, As, Bs, x8, par, C, es, drop, p, em, d, t, neg;
    __m256i A[2], B[2], P;
    uint32_t bits[4], aux[4];
    int j, S, emax;
    {
        /* inf/NaN, or a denormal with DN = 0: the general form */
        __m128i sp = _mm_or_si128(_mm_cmpeq_epi32(ea, m255), _mm_cmpeq_epi32(eb, m255));
        if (!dn) {
            __m128i z = _mm_setzero_si128(), fm = _mm_set1_epi32(0x7FFFFF);
            sp = _mm_or_si128(sp, _mm_andnot_si128(_mm_cmpeq_epi32(_mm_and_si128(va, fm), z), _mm_cmpeq_epi32(ea, z)));
            sp = _mm_or_si128(sp, _mm_andnot_si128(_mm_cmpeq_epi32(_mm_and_si128(vb, fm), z), _mm_cmpeq_epi32(eb, z)));
        }
        if (_mm_movemask_epi8(sp)) return sh4f_dot_any(a, 1, b, 1, round_to_zero, dn);
    }
    for (j = 0; j < 4; j++) {
        bits[j] = (b[j] & 0x3FFFFu) << 1;                        /* the mantissa's low 18 bits; bit -1 = 0 */
        aux[j] = sh4f_htab[bits[j] >> 8];
    }
    for (j = 0; j < 2; j++) {
        __m128i d0 = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i *)&sh4f_dtab[bits[2 * j] & 511u]),
                                        _mm_loadl_epi64((const __m128i *)&sh4f_dtab[(bits[2 * j] >> 8) & 511u]));
        __m128i d1 = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i *)&sh4f_dtab[bits[2 * j + 1] & 511u]),
                                        _mm_loadl_epi64((const __m128i *)&sh4f_dtab[(bits[2 * j + 1] >> 8) & 511u]));
        __m256i dd = _mm256_setr_m128i(d0, d1);
        __m256i mb = _mm256_setr_m128i(_mm_set1_epi16((short)a[2 * j]), _mm_set1_epi16((short)a[2 * j + 1]));
        __m256i xx = _mm256_add_epi16(_mm256_mullo_epi16(dd, mb), _mm256_srai_epi16(dd, 15));
        __m256i row = _mm256_mullo_epi16(xx, pow4);
        __m256i pv = _mm256_srli_epi16(_mm256_mullo_epi16(xx, pvc), 15);
        __m256i sg = _mm256_srli_epi16(row, 15);
        A[j] = _mm256_add_epi32(_mm256_madd_epi16(row, one16), _mm256_slli_epi32(_mm256_madd_epi16(sg, one16), 16));
        B[j] = _mm256_madd_epi16(_mm256_blend_epi16(sg, pv, 0xC0), wb);
    }
    /* sums: [p0, p2, p0, p2 | p1, p3, p1, p3] -> p0..p3 */
    A[0] = _mm256_hadd_epi32(A[0], A[1]); A[0] = _mm256_hadd_epi32(A[0], A[0]);
    B[0] = _mm256_hadd_epi32(B[0], B[1]); B[0] = _mm256_hadd_epi32(B[0], B[0]);
    As = _mm_unpacklo_epi32(_mm256_castsi256_si128(A[0]), _mm256_extracti128_si256(A[0], 1));
    Bs = _mm_unpacklo_epi32(_mm256_castsi256_si128(B[0]), _mm256_extracti128_si256(B[0], 1));
    nc = _mm_setr_epi32(-(int)(sh4f_ntab[bits[0] & 511u] + ((aux[0] & 1023u) << 8)), -(int)(sh4f_ntab[bits[1] & 511u] + ((aux[1] & 1023u) << 8)),
                        -(int)(sh4f_ntab[bits[2] & 511u] + ((aux[2] & 1023u) << 8)), -(int)(sh4f_ntab[bits[3] & 511u] + ((aux[3] & 1023u) << 8)));
    a8 = _mm_and_si128(_mm_srli_epi32(_mm_setr_epi32((int)aux[0], (int)aux[1], (int)aux[2], (int)aux[3]), 10), _mm_set1_epi32(3));
    x8 = _mm_xor_si128(_mm_and_si128(_mm_srli_epi32(a8, 1), fa), a8);
    par = _mm_and_si128(_mm_xor_si128(_mm_srli_epi32(Bs, 8), x8), one32);
    C = _mm_add_epi32(_mm_sub_epi32(nc, As), _mm_slli_epi32(_mm_sub_epi32(_mm_and_si128(_mm_srli_epi32(Bs, 1), one32), par), 16));
    P = _mm256_add_epi64(_mm256_mul_epu32(_mm256_cvtepu32_epi64(fb), _mm256_cvtepu32_epi64(fa)), _mm256_cvtepi32_epi64(C));
    P = _mm256_srli_epi64(_mm256_add_epi64(P, _mm256_set1_epi64x((int64_t)1 << 19)), 20);
    p = _mm256_castsi256_si128(_mm256_permutevar8x32_epi32(P, _mm256_setr_epi32(0, 2, 4, 6, 0, 2, 4, 6)));
    /* exponent sums, dropped products, emax, alignment, sum */
    es = _mm_add_epi32(ea, eb);
    drop = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi32(ea, _mm_setzero_si128()), _mm_cmpeq_epi32(eb, _mm_setzero_si128())),
                        _mm_cmpgt_epi32(_mm_set1_epi32(76), es));
    es = _mm_andnot_si128(drop, es);
    p = _mm_andnot_si128(drop, p);
    em = _mm_max_epi32(es, _mm_shuffle_epi32(es, 0x4E));
    em = _mm_max_epi32(em, _mm_shuffle_epi32(em, 0xB1));
    d = _mm_sub_epi32(em, es);
    t = _mm_srlv_epi32(p, d);
    neg = _mm_srai_epi32(_mm_xor_si128(va, vb), 31);
    t = _mm_sub_epi32(_mm_xor_si128(t, neg), neg);
    t = _mm_add_epi32(t, _mm_shuffle_epi32(t, 0x4E));
    t = _mm_add_epi32(t, _mm_shuffle_epi32(t, 0xB1));
    S = _mm_cvtsi128_si32(t);
    emax = _mm_cvtsi128_si32(em);
    return sh4f_round(S, emax, round_to_zero, dn);
}
#undef SH4F_AVX2

/* 1 if the CPU and OS support AVX2 */
#if defined(_MSC_VER)
#include <intrin.h>
#if defined(__clang__)
__attribute__((target("xsave")))
#endif
static int sh4f_have_avx2(void) {
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7) return 0;
    __cpuid(r, 1);
    if (!((r[2] >> 27) & 1) || !((r[2] >> 28) & 1)) return 0;    /* OSXSAVE, AVX */
    if ((_xgetbv(0) & 6) != 6) return 0;                         /* XMM and YMM state enabled */
    __cpuidex(r, 7, 0);
    return (r[1] >> 5) & 1;
}
#else
static int sh4f_have_avx2(void) { return __builtin_cpu_supports("avx2"); }
#endif
#define SH4F_HAVE_AVX2_FTRV 1
#endif

#undef SH4F_ESUM
#undef SH4F_EXP
#undef SH4F_MAN
#undef SH4F_FAST_OK

/* FSRRA value (sh4_fsrra of the model, denormals read as zero whatever DN:
 * the model's DN = 0 positive denormal is an FPU-error trap, which the
 * runtime does not take) with sh4f_arr in the cubic. */
SH4F_INLINE uint32_t sh4f_fsrra(uint32_t x, int round_to_zero) {
    uint32_t sign = x >> 31, exp = (x >> 23) & 0xFFu, man = x & 0x7FFFFFu;
    if (exp == 0xFFu) return (man || sign) ? 0x7FBFFFFFu : 0x00000000u;
    if (exp == 0) return (sign << 31) | 0x7F800000u;
    if (sign) return 0x7FBFFFFFu;
    {
        const int64_t K = (int64_t)1 << 19;
        int e = (int)exp - 127, parity = e & 1, k = (e - parity) / 2;
        int64_t m = (int64_t)man;
        int64_t node = (m + ((int64_t)1 << 18)) >> 19;
        int64_t t = m - node * ((int64_t)1 << 19);
        const sh4_fsrra_word_t *w = &sh4_fsrra_rom[(parity ? 17 : 0) + (int)node];
        int64_t dx = t * 16;
        int64_t sq = (sh4f_arr(dx, dx) + K) >> 23;
        int64_t T1 = sh4_fpu__sm(sh4f_arr((int64_t)w->rec1, dx) + K, 26 - w->e1);
        int64_t T2 = sh4_fpu__sm(sh4f_arr((int64_t)w->c2f * 512, sq) + K, 29);
        int64_t I = (sh4f_arr((int64_t)w->c3f * 256, sq) + K) >> 23;
        int64_t T3 = sh4_fpu__sm(sh4f_arr(dx, I) + K, 27);
        uint64_t W = (uint64_t)((int64_t)w->c0 - T1 + T2 - T3);
        int top = (W >> 26) ? 26 : 25, sh = top - 23;
        uint64_t q = W >> sh;
        if (!round_to_zero) {
            uint64_t r = W & (((uint64_t)1 << sh) - 1), h = (uint64_t)1 << (sh - 1);
            q += (r > h) || (r == h && (q & 1));
            if (q >> 24) { q >>= 1; top++; }
        }
        return ((uint32_t)(top - 26 - k + 127) << 23) | ((uint32_t)q & 0x7FFFFFu);
    }
}

#endif
