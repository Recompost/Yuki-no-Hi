/* SH-4 instruction helpers that are too large (or too rare) to inline in
 * generated code.  Semantics follow the Renesas "SH-4 Software Manual"
 * (REJ09B0318), section 9 (instruction descriptions); the pseudo-code from
 * the manual is quoted in the comments next to each implementation. */
#include "sh4.h"
#include "sh4rt.h"
#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
#include "sh4_fpu_fast.h"   /* bit-exact FIPR/FTRV/FSRRA (third_party/sh4_fpu_approx) */
#define SH4RT_FPU_FAST 1
#else
#include "sh4_approx.h"     /* the same model, portable C (no SSE2): docs/PORTABILITY.md */
#endif

#include <fenv.h>
#include <stdio.h>
#include <math.h>
#include <stdint.h>

#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
#include <xmmintrin.h>
#define SH4RT_HAVE_MXCSR 1
#elif defined(__aarch64__) && (defined(__GNUC__) || defined(__clang__))
/* AArch64 FPCR: RMode (bits 22-23; 00 to nearest, 11 toward zero) and FZ
 * (bit 24: denormal inputs and results flushed to zero, as MXCSR DAZ|FTZ) */
#define SH4RT_HAVE_FPCR 1
#define FPCR_FZ    (1ull << 24)
#define FPCR_RZ    (3ull << 22)
#define FPCR_MODE  (FPCR_FZ | FPCR_RZ)
static inline uint64_t fpcr_get(void) { uint64_t v; __asm__ volatile("mrs %0, fpcr" : "=r"(v)); return v; }
static inline void fpcr_set(uint64_t v) { __asm__ volatile("msr fpcr, %0" : : "r"(v)); }
#endif

#ifndef SH4RT_EMULATE_FP_MODES
#define SH4RT_EMULATE_FP_MODES 1
#endif

#define SR_MD 0x40000000u
#define SR_BL 0x10000000u
#define FPSCR_RM_MASK 0x00000003u
#define FPSCR_DN 0x00040000u
#define FPSCR_MASK 0x003FFFFFu /* bits 22-31 read as 0 */
#define SR_MASK 0x700083F3u   /* MD RB BL FD(15) M Q IMASK S T */

/* ------------------------------------------------------------------------
 * SR
 * The general register bank visible as R0-R7 is BANK1 only when SR.MD=1 and
 * SR.RB=1 (in user mode BANK0 is always used).  c->r[0..7] always holds the
 * *visible* bank and c->rbank the other one, so we swap when the effective
 * bank changes.  sh4_set_sr itself is inline in sh4.h (SR_MASK there is
 * 0x700083F3: MD RB BL FD(15) M Q IMASK S T).
 * ---------------------------------------------------------------------- */
void sh4_swap_rbank(sh4_ctx *c) {
    for (int i = 0; i < 8; i++) {
        uint32_t t = c->r[i];
        c->r[i] = c->rbank[i];
        c->rbank[i] = t;
    }
}

/* ------------------------------------------------------------------------
 * FPSCR
 * FR (bit 21) selects which bank is FR0-FR15; the other is XF0-XF15.
 * c->fr is always the visible bank, so a change of FR swaps the arrays.
 * RM (bits 1:0) and DN (bit 18) are mirrored into the host FPU so that
 * generated float code rounds like the SH-4 (1ST_READ.BIN starts with
 * FPSCR=0x00040000 from IP.BIN: round to nearest, denormals as zero).
 * ---------------------------------------------------------------------- */
static int fp_mode_applied;

static void apply_host_fp_mode(uint32_t fpscr) {
#if SH4RT_EMULATE_FP_MODES
    fesetround((fpscr & FPSCR_RM_MASK) == 1 ? FE_TOWARDZERO : FE_TONEAREST);
#ifdef SH4RT_HAVE_MXCSR
    {
        unsigned int csr = _mm_getcsr();
        if (fpscr & FPSCR_DN) csr |= 0x8040u;  /* FTZ | DAZ */
        else csr &= ~0x8040u;
        _mm_setcsr(csr);
    }
#elif defined(SH4RT_HAVE_FPCR)
    {
        uint64_t v = fpcr_get() & ~FPCR_MODE;
        if (fpscr & FPSCR_DN) v |= FPCR_FZ;
        if ((fpscr & FPSCR_RM_MASK) == 1) v |= FPCR_RZ;
        fpcr_set(v);
    }
#endif
#else
    (void)fpscr;
#endif
}

void sh4_set_fpscr(sh4_ctx *c, uint32_t v) {
    uint32_t old = c->fpscr;
    v &= FPSCR_MASK;
    if ((old ^ v) & FPSCR_FR) {
        sh4_freg tmp[16];
        memcpy(tmp, c->fr, sizeof tmp);
        memcpy(c->fr, c->xf, sizeof tmp);
        memcpy(c->xf, tmp, sizeof tmp);
    }
    c->fpscr = v;
    if ((old ^ v) & (FPSCR_RM_MASK | FPSCR_DN) || !fp_mode_applied) {
        apply_host_fp_mode(v);
        fp_mode_applied = 1;
    }
}

/* The host FPU mode is per host thread AND per Windows fiber (a new fiber
 * starts with MXCSR = 0x1F80: round to nearest, no FTZ/DAZ), and host code
 * (drivers, APIs) may change it.  fiber.c calls sh4rt_fp_resync after every
 * switch; sh4_poll calls sh4rt_fp_check, which restores a clobbered mode. */
void sh4rt_fp_resync(sh4_ctx *c) {
    apply_host_fp_mode(c->fpscr);
    fp_mode_applied = 1;
}

static uint64_t g_fp_clobbers;

void sh4rt_fp_check(sh4_ctx *c) {
#if SH4RT_EMULATE_FP_MODES && defined(SH4RT_HAVE_MXCSR)
    unsigned int want = 0;
    if (c->fpscr & FPSCR_DN) want |= 0x8040u;                     /* FTZ | DAZ */
    if ((c->fpscr & FPSCR_RM_MASK) == 1) want |= 0x6000u;         /* RC = toward zero */
    if ((_mm_getcsr() & 0xE040u) != want) {
        if (g_fp_clobbers++ < 4)
            fprintf(stderr, "[fpu] host FP mode changed under the guest (MXCSR=0x%04X, "
                            "FPSCR=0x%08X): restored\n", _mm_getcsr(), c->fpscr);
        apply_host_fp_mode(c->fpscr);
    }
#elif SH4RT_EMULATE_FP_MODES && defined(SH4RT_HAVE_FPCR)
    uint64_t want = 0;
    if (c->fpscr & FPSCR_DN) want |= FPCR_FZ;
    if ((c->fpscr & FPSCR_RM_MASK) == 1) want |= FPCR_RZ;
    if ((fpcr_get() & FPCR_MODE) != want) {
        if (g_fp_clobbers++ < 4)
            fprintf(stderr, "[fpu] host FP mode changed under the guest (FPCR=0x%08llX, "
                            "FPSCR=0x%08X): restored\n", (unsigned long long)fpcr_get(), c->fpscr);
        apply_host_fp_mode(c->fpscr);
    }
#else
    (void)c;
#endif
}

uint64_t sh4rt_fp_clobbers(void) { return g_fp_clobbers; }

/* FRCHG: FPSCR ^= 0x00200000 (PR must be 0; not checked). */
void sh4_frchg(sh4_ctx *c) {
    sh4_set_fpscr(c, c->fpscr ^ FPSCR_FR);
}

/* ------------------------------------------------------------------------
 * DIV1 Rm,Rn  -- one step of non-restoring division.  Manual pseudo-code:
 *
 *   old_q = Q;
 *   Q = (unsigned char)((0x80000000 & R[n]) != 0);
 *   tmp2 = R[m];
 *   R[n] <<= 1;
 *   R[n] |= (unsigned long)T;
 *   switch (old_q) {
 *   case 0: switch (M) {
 *       case 0: tmp0 = R[n]; R[n] -= tmp2; tmp1 = (R[n] > tmp0);
 *               switch (Q) { case 0: Q = tmp1; break;
 *                            case 1: Q = (unsigned char)(tmp1 == 0); break; }
 *               break;
 *       case 1: tmp0 = R[n]; R[n] += tmp2; tmp1 = (R[n] < tmp0);
 *               switch (Q) { case 0: Q = (unsigned char)(tmp1 == 0); break;
 *                            case 1: Q = tmp1; break; }
 *               break; }
 *       break;
 *   case 1: switch (M) {
 *       case 0: tmp0 = R[n]; R[n] += tmp2; tmp1 = (R[n] < tmp0);
 *               switch (Q) { case 0: Q = tmp1; break;
 *                            case 1: Q = (unsigned char)(tmp1 == 0); break; }
 *               break;
 *       case 1: tmp0 = R[n]; R[n] -= tmp2; tmp1 = (R[n] > tmp0);
 *               switch (Q) { case 0: Q = (unsigned char)(tmp1 == 0); break;
 *                            case 1: Q = tmp1; break; }
 *               break; }
 *       break;
 *   }
 *   T = (Q == M);
 *
 * Note R[m] is latched before R[n] is shifted (matters for DIV1 Rn,Rn).
 *
 * Implemented inline in sh4.h (sh4_div1): it runs 32 times per library
 * division.  There the four cases collapse to: subtract when old_q == M,
 * else add; Q = Rn[31] ^ tmp1 ^ M (case by case: old_q=0,M=0 sub, Q ^= tmp1;
 * old_q=0,M=1 add, Q = !(Q ^ tmp1); old_q=1,M=0 add, Q ^= tmp1;
 * old_q=1,M=1 sub, Q = !(Q ^ tmp1)); T = (Q == M).
 * ---------------------------------------------------------------------- */

/* ------------------------------------------------------------------------
 * MAC.L @Rm+,@Rn+   Signed 32x32 -> 64 multiply-accumulate into MACH:MACL.
 * Manual (abridged):
 *   tempn = (long)Read_Long(R[n]); R[n] += 4;
 *   tempm = (long)Read_Long(R[m]); R[m] += 4;
 *   ... 64-bit product Res2:Res0 ...
 *   if (S == 1) {
 *       Res0 = Res0 + MACL; if (MACL > Res0) Res2++;
 *       Res2 += (MACH & 0x0000FFFF);
 *       if (((long)Res2 < 0) && (Res2 < 0xFFFF8000)) { Res2 = 0x00008000; Res0 = 0x00000000; }
 *       else if (((long)Res2 > 0) && (Res2 > 0x00007FFF)) { Res2 = 0x00007FFF; Res0 = 0xFFFFFFFF; }
 *       MACH = Res2; MACL = Res0;
 *   } else {
 *       Res0 = Res0 + MACL; if (MACL > Res0) Res2++;
 *       Res2 += MACH; MACH = Res2; MACL = Res0;
 *   }
 * The manual's prose specifies S=1 as "the result is saturated to 48 bits"
 * (range 0xFFFF8000_00000000 .. 0x00007FFF_FFFFFFFF).  The pseudo-code above
 * is known to be sloppy at the edges (it does not sign-extend MACH[15:0] and
 * writes 0x00008000 for negative saturation), so we implement the
 * documented 48-bit saturation: the accumulator is MACH[15:0]:MACL treated
 * as a signed 48-bit value, and the result is stored sign-extended to 64.
 *
 * Read order/increments follow the pseudo-code exactly: @Rn is read and Rn
 * incremented before @Rm is read, so MAC.L @Rn+,@Rn+ reads two consecutive
 * longs and advances Rn by 8.
 * ---------------------------------------------------------------------- */
void sh4_mac_l(sh4_ctx *c, int n, int m) {
    int32_t tempn = (int32_t)sh4_read32(c, c->r[n]);
    c->r[n] += 4;
    int32_t tempm = (int32_t)sh4_read32(c, c->r[m]);
    c->r[m] += 4;

    int64_t mul = (int64_t)tempn * (int64_t)tempm;
    if (c->s) {
        /* 48-bit accumulator, sign-extended */
        uint64_t raw = ((uint64_t)(c->mach & 0xFFFFu) << 32) | c->macl;
        int64_t acc = (int64_t)(raw << 16) >> 16;
        /* |mul| < 2^62 and |acc| < 2^47, so the sum cannot overflow int64 */
        int64_t res = acc + mul;
        const int64_t max48 = (int64_t)0x00007FFFFFFFFFFFLL;
        const int64_t min48 = -(int64_t)0x0000800000000000LL;
        if (res > max48) res = max48;
        else if (res < min48) res = min48;
        c->mach = (uint32_t)((uint64_t)res >> 32);
        c->macl = (uint32_t)(uint64_t)res;
    } else {
        uint64_t acc = ((uint64_t)c->mach << 32) | c->macl;
        acc += (uint64_t)mul;
        c->mach = (uint32_t)(acc >> 32);
        c->macl = (uint32_t)acc;
    }
}

/* ------------------------------------------------------------------------
 * MAC.W @Rm+,@Rn+   Signed 16x16 -> 32 multiply-accumulate.  Manual:
 *   tempn = (long)Read_Word(R[n]); R[n] += 2;
 *   tempm = (long)Read_Word(R[m]); R[m] += 2;
 *   templ = MACL;
 *   tempm = ((long)(short)tempn * (long)(short)tempm);
 *   if ((long)MACL >= 0) dest = 0; else dest = 1;
 *   if ((long)tempm >= 0) { src = 0; tempn = 0; }
 *   else                  { src = 1; tempn = 0xFFFFFFFF; }
 *   src += dest;
 *   MACL += tempm;
 *   if ((long)MACL >= 0) ans = 0; else ans = 1;
 *   ans += dest;
 *   if (S == 1) {
 *       if (ans == 1) {
 *           if (src == 0) MACL = 0x7FFFFFFF;
 *           if (src == 2) MACL = 0x80000000;
 *       }
 *   } else {
 *       MACH += tempn;
 *       if (templ > MACL) MACH += 1;
 *   }
 * i.e. with S=1 the 32-bit MACL accumulation saturates and MACH is left
 * unchanged; with S=0 it is a full 64-bit accumulation into MACH:MACL.
 * ---------------------------------------------------------------------- */
void sh4_mac_w(sh4_ctx *c, int n, int m) {
    uint32_t tempn = sh4_read16(c, c->r[n]);
    c->r[n] += 2;
    uint32_t tempm = sh4_read16(c, c->r[m]);
    c->r[m] += 2;

    uint32_t templ = c->macl;
    int32_t prod = (int32_t)(int16_t)tempn * (int32_t)(int16_t)tempm;
    uint32_t dest = ((int32_t)c->macl >= 0) ? 0u : 1u;
    uint32_t src, ext;
    if (prod >= 0) { src = 0; ext = 0; }
    else           { src = 1; ext = 0xFFFFFFFFu; }
    src += dest;
    c->macl += (uint32_t)prod;
    uint32_t ans = ((int32_t)c->macl >= 0) ? 0u : 1u;
    ans += dest;
    if (c->s) {
        if (ans == 1) {
            if (src == 0) c->macl = 0x7FFFFFFFu;
            if (src == 2) c->macl = 0x80000000u;
        }
    } else {
        c->mach += ext;
        if (templ > c->macl) c->mach += 1;
    }
}

/* ------------------------------------------------------------------------
 * FSCA FPUL,DRn (sh4_fsca in sh4.h): the sine of all 65,536 angles from the
 * hardware model (third_party/sh4_fpu_approx), one table per rounding mode
 * (RN, RZ); cos(a) = sin(a + 0x4000).  Integer arithmetic only, so the host
 * rounding mode does not matter.  Built once (about 14 ms for both); the
 * tables' SHA-256 equal the published ones (test_fpu_approx).
 * ---------------------------------------------------------------------- */
static uint32_t fsca_rn[65536], fsca_rz[65536];
const uint32_t *sh4_fsca_tab[2];

void sh4_fsca_init(void) {
    if (sh4_fsca_tab[0]) return;
    for (uint32_t a = 0; a < 65536u; a++) {
        fsca_rn[a] = sh4ax_fsca_sin(a, 0);
        fsca_rz[a] = sh4ax_fsca_sin(a, 1);
    }
    sh4_fsca_tab[1] = fsca_rz;
    sh4_fsca_tab[0] = fsca_rn;
}

/* ------------------------------------------------------------------------
 * FIPR / FTRV / FSRRA (sh4.h): the fast bit-exact forms of sh4_fpu_fast.h
 * ---------------------------------------------------------------------- */
#ifdef SH4RT_FPU_FAST
/* the AVX2 forms where the CPU has AVX2 (-1: not checked yet); the SSE2
 * forms give the same bits */
#ifdef SH4F_HAVE_AVX2_FTRV
static int fpu_avx2 = -1;
#define FPU_AVX2() (SH4_UNLIKELY(fpu_avx2 < 0) ? (fpu_avx2 = sh4f_have_avx2()) : fpu_avx2)
#endif

void sh4_fipr(sh4_ctx *c, int n, int m) {
    uint32_t a[4], b[4];
    for (int i = 0; i < 4; i++) { a[i] = c->fr[m + i].u; b[i] = c->fr[n + i].u; }
#ifdef SH4F_HAVE_AVX2_FTRV
    if (FPU_AVX2()) { c->fr[n + 3].u = sh4f_fipr_avx2(a, b, SH4_RZ(c), SH4_DN(c)); return; }
#endif
    c->fr[n + 3].u = sh4f_dot(a, 1, b, 1, SH4_RZ(c), SH4_DN(c));
}

/* per thread: the matrix-only part of FTRV for the last matrix seen */
#if defined(_MSC_VER)
static __declspec(thread) sh4f_mcache ftrv_cache;
#else
static _Thread_local sh4f_mcache ftrv_cache;
#endif

void sh4_ftrv(sh4_ctx *c, int n) {
    uint32_t v[4], x[16], out[4];
    for (int i = 0; i < 4; i++) v[i] = c->fr[n + i].u;
    for (int i = 0; i < 16; i++) x[i] = c->xf[i].u;
#ifdef SH4F_HAVE_AVX2_FTRV
    if (FPU_AVX2()) sh4f_ftrv_avx2(v, x, SH4_RZ(c), SH4_DN(c), &ftrv_cache, out);
    else
#endif
    sh4f_ftrv(v, x, SH4_RZ(c), SH4_DN(c), &ftrv_cache, out);
    for (int i = 0; i < 4; i++) c->fr[n + i].u = out[i];
}

uint32_t sh4_fsrra(sh4_ctx *c, uint32_t x) {
    return sh4f_fsrra(x, SH4_RZ(c));
}
#else /* !SH4RT_FPU_FAST: the reference model itself (same bits, slower) */
void sh4_fipr(sh4_ctx *c, int n, int m) {
    uint32_t a[4], b[4], cause;
    for (int i = 0; i < 4; i++) { a[i] = c->fr[m + i].u; b[i] = c->fr[n + i].u; }
    c->fr[n + 3].u = sh4_fipr__dot(a, 1, b, 1, SH4_RZ(c), SH4_DN(c), &cause);
}

void sh4_ftrv(sh4_ctx *c, int n) {
    uint32_t v[4], x[16], out[4], cause;
    for (int i = 0; i < 4; i++) v[i] = c->fr[n + i].u;
    for (int i = 0; i < 16; i++) x[i] = c->xf[i].u;
    for (int i = 0; i < 4; i++) out[i] = sh4_fipr__dot(v, 1, x + i, 4, SH4_RZ(c), SH4_DN(c), &cause);
    for (int i = 0; i < 4; i++) c->fr[n + i].u = out[i];
}

uint32_t sh4_fsrra(sh4_ctx *c, uint32_t x) {
    return sh4ax_fsrra(x, SH4_RZ(c));
}
#endif /* SH4RT_FPU_FAST */

/* ------------------------------------------------------------------------
 * FMAC, rare path (sh4_fmac in sh4.h): r = ab + d rounded to nearest in
 * double lies exactly halfway between two floats.  If that sum was inexact,
 * rounding r to float would tie-break on r rather than on the exact value:
 * move r one double ulp toward the exact value first.  The error of the sum
 * is exact by Knuth's TwoSum (valid in round to nearest; ab and d are far
 * from the double underflow range).
 * ---------------------------------------------------------------------- */

double sh4_fmac_tie(double ab, double d, double r) {
    double bv = r - ab;
    double av = r - bv;
    double err = (ab - av) + (d - bv);
    if (err == 0.0 || r != r) return r;
    uint64_t u = sh4_dbits(r);
    u += ((err > 0.0) == (r > 0.0)) ? 1u : (uint64_t)-1;   /* magnitude up or down */
    return sh4_bitsd(u);
}
