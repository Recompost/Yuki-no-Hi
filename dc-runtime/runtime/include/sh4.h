/* SH-4 guest state and helpers used by recompiled code.
 *
 * Generated functions have the signature  void sub_XXXXXXXX(sh4_ctx *c)
 * and operate entirely on *c and guest memory.
 */
#ifndef SH4_H
#define SH4_H

#include <math.h>
#include <setjmp.h>
#include <stdint.h>
#include <string.h>
#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#define SH4_INLINE static __forceinline
#define SH4_LIKELY(x) (x)
#define SH4_UNLIKELY(x) (x)
#else
#define SH4_INLINE static inline __attribute__((always_inline))
#define SH4_LIKELY(x) __builtin_expect(!!(x), 1)   /* main RAM: keep the slow path out of line */
#define SH4_UNLIKELY(x) __builtin_expect(!!(x), 0)
#endif

/* FSQRT: the SSE instruction itself, never a C library call, so every
 * compiler and C runtime gives the same bits under the guest's rounding mode
 * (MXCSR) and the same denormal/NaN handling (review M5). */
#if defined(__x86_64__) || defined(_M_X64)
SH4_INLINE float sh4_sqrtf(float x) { return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x))); }
SH4_INLINE double sh4_sqrtd(double x) { __m128d v = _mm_set_sd(x); return _mm_cvtsd_f64(_mm_sqrt_sd(v, v)); }
#elif defined(__aarch64__) && (defined(__GNUC__) || defined(__clang__))
/* the same on AArch64: FSQRT, rounded by FPCR (RMode, FZ) like the SSE form by MXCSR */
/* volatile: never moved across the FPCR writes in helpers.c */
SH4_INLINE float sh4_sqrtf(float x) { float r; __asm__ volatile("fsqrt %s0, %s1" : "=w"(r) : "w"(x)); return r; }
SH4_INLINE double sh4_sqrtd(double x) { double r; __asm__ volatile("fsqrt %d0, %d1" : "=w"(r) : "w"(x)); return r; }
#else
SH4_INLINE float sh4_sqrtf(float x) { return sqrtf(x); }
SH4_INLINE double sh4_sqrtd(double x) { return sqrt(x); }
#endif

typedef union {
    float f;
    uint32_t u;
} sh4_freg;

typedef struct sh4_ctx {
    uint32_t r[16];
    uint32_t rbank[8];      /* the inactive R0-R7 bank */
    uint32_t t, s, q, m;    /* SR bits kept unpacked */
    uint32_t sr_rest;       /* SR without T/S/Q/M */
    uint32_t gbr, vbr, ssr, spc, sgr, dbr;
    uint32_t mach, macl, pr;
    uint32_t fpscr, fpul;
    sh4_freg fr[16];        /* current bank */
    sh4_freg xf[16];        /* other bank (XMTRX) */
    uint8_t *ram;           /* 16 MiB main RAM */
    uint64_t cycles;        /* guest time: generated code adds each block's instruction count */
    uint64_t next_event;    /* poll sites call sh4_poll() once cycles >= next_event;
                               set to 0 to force delivery of a newly pending interrupt */
    uint32_t cpi_x;         /* cycles per instruction above 1, 16.16 fixed point (0 = 1 cycle
                               per instruction; $ILLBLEED_CPI, see sched.c) */
    uint32_t cpi_acc;       /* fraction of a cycle carried between blocks (16.16) */
    int64_t cpi_d;          /* what SH4_TICK adds per instruction above 1 (16.16, signed): cpi_x,
                               or below it for the rest of a guest frame that would overrun
                               (framepace.c, "Smooth out the original's slowdowns").  Not in
                               save states as such: cpi_x and framepace's own record rebuild it */
} sh4_ctx;

typedef void (*sh4_func)(sh4_ctx *c);

/* ---- SR / FPSCR ---- */
#define SR_T 0x00000001u
#define SR_S 0x00000002u
#define SR_Q 0x00000100u
#define SR_M 0x00000200u
#define SR_RB 0x20000000u
#define FPSCR_PR 0x00080000u
#define FPSCR_SZ 0x00100000u
#define FPSCR_FR 0x00200000u

SH4_INLINE uint32_t sh4_get_sr(sh4_ctx *c) {
    return c->sr_rest | c->t | (c->s << 1) | (c->q << 8) | (c->m << 9);
}
void sh4_swap_rbank(sh4_ctx *c);                /* exchange R0-R7 with the other bank */
/* LDC Rm,SR (inline: the SDK's interrupt masking runs it constantly).
 * R0-R7 is BANK1 only when MD=1 and RB=1; c->r[0..7] always holds the
 * visible bank, so a change of the effective bank swaps (helpers.c). */
SH4_INLINE void sh4_set_sr(sh4_ctx *c, uint32_t v) {
    v &= 0x700083F3u;   /* MD RB BL FD M Q IMASK S T */
    uint32_t o = c->sr_rest;
    if (((o >> 30) & (o >> 29) & 1u) != ((v >> 30) & (v >> 29) & 1u)) sh4_swap_rbank(c);
    c->t = v & 1u;
    c->s = (v >> 1) & 1u;
    c->q = (v >> 8) & 1u;
    c->m = (v >> 9) & 1u;
    c->sr_rest = v & ~(SR_T | SR_S | SR_Q | SR_M);
}
void sh4_set_fpscr(sh4_ctx *c, uint32_t v);    /* handles FR bank switch */
void sh4_frchg(sh4_ctx *c);

/* ---- memory ----
 * Main RAM (area 3, 0x0C000000-0x0FFFFFFF, 16 MiB mirrored) is accessed
 * directly; everything else goes to the runtime's slow path. */
uint32_t sh4_mmio_read(sh4_ctx *c, uint32_t addr, int size);
void sh4_mmio_write(sh4_ctx *c, uint32_t addr, uint32_t val, int size);
void sh4_sq_flush(sh4_ctx *c, uint32_t addr);

/* (a & 0x1C000000) == 0x0C000000 && a < 0xE0000000, which depends only on
 * bits 31:26: one bit test instead of two compares (bit k set for k = a>>26
 * in 0x03, 0x0B, ..., 0x33) */
#define SH4_IS_RAM(a) ((int)((0x0008080808080808ull >> ((uint32_t)(a) >> 26)) & 1u))
#define SH4_RAM_OFF(a) ((a) & 0x00FFFFFFu)

SH4_INLINE uint32_t sh4_read8(sh4_ctx *c, uint32_t a) {
    if (SH4_LIKELY(SH4_IS_RAM(a))) return c->ram[SH4_RAM_OFF(a)];
    return sh4_mmio_read(c, a, 1) & 0xFF;
}
SH4_INLINE uint32_t sh4_read16(sh4_ctx *c, uint32_t a) {
    if (SH4_LIKELY(SH4_IS_RAM(a))) { uint16_t v; memcpy(&v, c->ram + SH4_RAM_OFF(a), 2); return v; }
    return sh4_mmio_read(c, a, 2) & 0xFFFF;
}
SH4_INLINE uint32_t sh4_read32(sh4_ctx *c, uint32_t a) {
    if (SH4_LIKELY(SH4_IS_RAM(a))) { uint32_t v; memcpy(&v, c->ram + SH4_RAM_OFF(a), 4); return v; }
    return sh4_mmio_read(c, a, 4);
}
SH4_INLINE void sh4_write8(sh4_ctx *c, uint32_t a, uint32_t v) {
    if (SH4_LIKELY(SH4_IS_RAM(a))) { c->ram[SH4_RAM_OFF(a)] = (uint8_t)v; return; }
    sh4_mmio_write(c, a, v & 0xFF, 1);
}
SH4_INLINE void sh4_write16(sh4_ctx *c, uint32_t a, uint32_t v) {
    if (SH4_LIKELY(SH4_IS_RAM(a))) { uint16_t x = (uint16_t)v; memcpy(c->ram + SH4_RAM_OFF(a), &x, 2); return; }
    sh4_mmio_write(c, a, v & 0xFFFF, 2);
}
/* The store queues (0xE0000000-0xE3FFFFFF; SQ0/SQ1 by address bit 5, the
 * 32 bytes of each repeat): Ninja writes every vertex there with 32-bit
 * stores, then PREF bursts them.  An aligned word lands at byte (a & 63)
 * of sh4_sq_mem, exactly what sh4_mmio_write does with it; inline, that
 * saves an out-of-line call per word (~9% of SH-4 thread time in play). */
extern uint8_t sh4_sq_mem[2][32];
#define SH4_IS_SQ32(a) (((uint32_t)(a) & 0xFC000003u) == 0xE0000000u)
SH4_INLINE void sh4_write32(sh4_ctx *c, uint32_t a, uint32_t v) {
    if (SH4_LIKELY(SH4_IS_RAM(a))) { memcpy(c->ram + SH4_RAM_OFF(a), &v, 4); return; }
    if (SH4_IS_SQ32(a)) { memcpy(&sh4_sq_mem[0][0] + (a & 63u), &v, 4); return; }
    sh4_mmio_write(c, a, v, 4);
}
#define RD8S(a)  ((uint32_t)(int32_t)(int8_t)sh4_read8(c, (a)))
#define RD16S(a) ((uint32_t)(int32_t)(int16_t)sh4_read16(c, (a)))
#define RD32(a)  sh4_read32(c, (a))
#define WR8(a, v)  sh4_write8(c, (a), (v))
#define WR16(a, v) sh4_write16(c, (a), (v))
#define WR32(a, v) sh4_write32(c, (a), (v))

/* pref @Rn: a store-queue burst when Rn is in 0xE0000000-0xE3FFFFFF */
SH4_INLINE void sh4_pref(sh4_ctx *c, uint32_t a) {
    if ((a & 0xFC000000u) == 0xE0000000u) sh4_sq_flush(c, a);
}

/* ---- time and interrupts ----
 * Generated code emits SH4_TICK at every block start (n = the block's
 * instruction count) and SH4_POLL at function entry and at loop headers
 * (targets of backward branches). sh4_poll runs due scheduler events and
 * delivers pending interrupts by calling the guest handler at VBR+0x600.
 * An instruction costs 1 cycle, plus cpi_d/65536: cpi_x when $ILLBLEED_CPI > 1,
 * negative (down to a quarter of the cost) while framepace.c lightens an
 * overrunning frame.  The extra is off the fast path: one test of cpi_d per
 * block.  a >> 16 of a negative a is the floor (arithmetic shift), so the
 * carried fraction stays in 0..65535 and time never goes back. */
void sh4_poll(sh4_ctx *c);
SH4_INLINE void sh4_tick_extra(sh4_ctx *c, uint32_t n) {
    int64_t a = (int64_t)c->cpi_acc + (int64_t)n * c->cpi_d;
    c->cycles += (uint64_t)(a >> 16);
    c->cpi_acc = (uint32_t)(a & 0xFFFF);
}
#define SH4_TICK(c, n) do { (c)->cycles += (n); \
    if (SH4_UNLIKELY((c)->cpi_d)) sh4_tick_extra((c), (uint32_t)(n)); } while (0)
#define SH4_POLL(c) do { if (SH4_UNLIKELY((c)->cycles >= (c)->next_event)) sh4_poll(c); } while (0)
/* Function entry (emitted instead of SH4_POLL): the same fast path; the slow
 * path sh4_poll_entry polls and may then run the whole function itself as a
 * shadow check against the interpreter ($ILLBLEED_SHADOW, shadow.c), in which
 * case it returns 1 and the function returns at once. */
int sh4_poll_entry(sh4_ctx *c, uint32_t pc, sh4_func self);
#define SH4_POLL_ENTRY(c, pc, self) do { if (SH4_UNLIKELY((c)->cycles >= (c)->next_event) && \
    sh4_poll_entry((c), (pc), (self))) return; } while (0)

/* ---- control flow into the runtime ---- */
void sh4_call(sh4_ctx *c, uint32_t target);           /* indirect call/jump */

/* ---- guest setjmp/longjmp (fibers; runtime/src/fiber.c) ----
 * A call to the guest's setjmp runs it (it fills the guest jmp_buf at R4),
 * then takes a host setjmp in the CALLER's frame, registered under the guest
 * buffer.  The runtime's longjmp (sh4rt_longjmp, bound in config/hle.txt)
 * restores the guest registers and comes back here with a host longjmp, on
 * this host fiber or after switching to the fiber that owns this frame. */
jmp_buf *sh4_setjmp_slot(sh4_ctx *c, uint32_t guest_buf);
#define SH4_SETJMP(c, guest_setjmp) do { \
        jmp_buf *sh4_jb_ = sh4_setjmp_slot((c), (c)->r[4]); \
        (guest_setjmp)(c); \
        (void)setjmp(*sh4_jb_); \
    } while (0)
void sh4_trapa(sh4_ctx *c, uint32_t imm, uint32_t pc);
void sh4_sleep(sh4_ctx *c, uint32_t pc);
void sh4_rte(sh4_ctx *c, uint32_t pc);
void sh4_illegal(sh4_ctx *c, uint32_t pc);
void sh4_bad_jump(sh4_ctx *c, uint32_t pc, uint32_t target);

/* ---- integer helpers ---- */
SH4_INLINE uint32_t sh4_shad(uint32_t n, uint32_t m) {
    int32_t s = (int32_t)m;
    if (s >= 0) return n << (s & 31);
    if ((s & 31) == 0) return (uint32_t)((int32_t)n >> 31);
    return (uint32_t)((int32_t)n >> ((~s & 31) + 1));
}
SH4_INLINE uint32_t sh4_shld(uint32_t n, uint32_t m) {
    int32_t s = (int32_t)m;
    if (s >= 0) return n << (s & 31);
    if ((s & 31) == 0) return 0;
    return n >> ((~s & 31) + 1);
}
/* DIV1 Rm,Rn: one step of non-restoring division (manual pseudo-code and
 * notes in helpers.c).  Inline because library division runs it 32 times
 * per call.  The manual's four (old Q, M) cases reduce to: subtract when
 * old Q == M, else add; new Q = Rn[31] ^ carry/borrow ^ M; T = (Q == M). */
SH4_INLINE void sh4_div1(sh4_ctx *c, int n, int m) {
    uint32_t tmp2 = c->r[m];                       /* latched before Rn shifts */
    uint32_t q = c->r[n] >> 31;
    uint32_t tmp0 = (c->r[n] << 1) | (c->t & 1u);
    uint32_t rn, tmp1;
    if (c->q == c->m) { rn = tmp0 - tmp2; tmp1 = rn > tmp0; }
    else              { rn = tmp0 + tmp2; tmp1 = rn < tmp0; }
    c->r[n] = rn;
    q ^= tmp1 ^ c->m;
    c->q = q;
    c->t = q == c->m;
}
/* DIV0U followed by k x (ROTCL Rq ; DIV1 Rd,Rr), Rq/Rd/Rr distinct (the
 * library's _divlu/_modlu: unsigned division of the (32 + k)-bit value
 * Rr:Rq[31:32-k] by Rd), in one step.  Called right after DIV0U (M = Q =
 * T = 0).  While Rr < Rd the partial remainder stays in [-Rd, Rd), so this
 * is plain non-restoring division: the bits shifted into Rq are the
 * quotient's (T = the last one), and Rr ends as the remainder, or the
 * remainder - Rd when the last step left it negative (Q = 1).  Returns 0 and
 * changes nothing when Rr >= Rd (the caller then runs the steps); checked
 * against the steps in test_helpers. */
SH4_INLINE int sh4_divu_chain(sh4_ctx *c, int q, int d, int r, int k) {
    uint32_t D = c->r[d], R = c->r[r], X = c->r[q];
    if (SH4_UNLIKELY(R >= D)) return 0;
    uint64_t N = ((uint64_t)R << k) | (k >= 32 ? X : X >> (32 - k));
    uint32_t quot, rem;
    if ((N >> 32) == 0) { quot = (uint32_t)N / D; rem = (uint32_t)N % D; }   /* 32-bit divide when it fits */
    else { quot = (uint32_t)(N / D); rem = (uint32_t)(N % D); }
    uint32_t last = quot & 1u;
    c->r[q] = (uint32_t)((uint64_t)X << k) | (quot >> 1);
    c->r[r] = last ? rem : rem - D;
    c->t = last;
    c->q = last ^ 1u;
    c->m = 0;
    return 1;
}
void sh4_mac_l(sh4_ctx *c, int n, int m);
void sh4_mac_w(sh4_ctx *c, int n, int m);

/* ---- FPU helpers ---- */
SH4_INLINE double sh4_get_dr(sh4_ctx *c, int n) {
    uint64_t v = ((uint64_t)c->fr[n].u << 32) | c->fr[n + 1].u;
    double d; memcpy(&d, &v, 8); return d;
}
SH4_INLINE void sh4_set_dr(sh4_ctx *c, int n, double d) {
    uint64_t v; memcpy(&v, &d, 8);
    c->fr[n].u = (uint32_t)(v >> 32); c->fr[n + 1].u = (uint32_t)v;
}
SH4_INLINE uint32_t sh4_ftrc(float f) {
    if (f != f) return 0x80000000u;
    if (f >= 2147483648.0f) return 0x7FFFFFFFu;
    if (f < -2147483648.0f) return 0x80000000u;
    return (uint32_t)(int32_t)f;
}
SH4_INLINE uint32_t sh4_ftrc_d(double f) {
    if (f != f) return 0x80000000u;
    if (f >= 2147483648.0) return 0x7FFFFFFFu;
    if (f < -2147483648.0) return 0x80000000u;
    return (uint32_t)(int32_t)f;
}
SH4_INLINE uint64_t sh4_dbits(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
SH4_INLINE double sh4_bitsd(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }

/* Bit-exact to real hardware (probe disc 2; .claude/skills/dreamcast-recomp-
 * findings/cpu-runtime.md).  The float operations below run in double and
 * round once to float at the end, in the host mode that mirrors FPSCR.RM/DN
 * (helpers.c): RN or RZ, FTZ|DAZ when DN=1.  A float->double conversion
 * reads a denormal as 0 under DAZ, like the SH-4 with DN=1. */

/* FIPR/FTRV/FSRRA/FSCA: the bit-exact hardware model of
 * third_party/sh4_fpu_approx (MIT, S. K. Mitsis Poiitidis; verified there
 * against a real Dreamcast), in the fast forms of sh4_fpu_fast.h, called
 * out of line (helpers.c) to keep the translated code small.  Values follow
 * FPSCR.RM (RN/RZ) and FPSCR.DN; FPSCR cause/flag bits are not kept (the
 * runtime keeps none for any FPU instruction).
 * FIPR FVm,FVn: the FVn elements are the Booth-recoded multiplier operands;
 * FTRV: the matrix elements are. */
#define SH4_RZ(c) (((c)->fpscr & 3u) == 1u)
#define SH4_DN(c) ((int)(((c)->fpscr >> 18) & 1u))
void sh4_fipr(sh4_ctx *c, int n, int m);
void sh4_ftrv(sh4_ctx *c, int n);

/* FMAC FR0,FRm,FRn: fused, one rounding (FR0*FRm + FRn).  a*b is exact in
 * double; the double sum, rounded to float, is the fused result except when
 * the double rounding hits a float halfway point in round to nearest (low 29
 * bits 0x10000000): sh4_fmac_tie (helpers.c) then nudges it by one double
 * ulp toward the exact value.  In RZ, truncating twice equals truncating
 * once.  Agrees with an FMA3 vfmadd on every case tested (test_helpers). */
double sh4_fmac_tie(double ab, double d, double r);
/* DN = 1 and a result below 2^-126 (real hardware, probe disc 3): the SH-4
 * rounds it at the denormal position first and flushes it only if it stays
 * denormal, so in RN |exact| >= (2^24 - 1) * 2^-150 gives +-2^-126 where SSE
 * FTZ gives +-0 (3F7FFFFF * 00800000, 00FFFFFF / 2).  Called when the host
 * result is zero; exact = the double value (exact for FMUL and FMAC's sum,
 * correctly rounded for FDIV, which cannot cross the threshold).  Inline and
 * without a call: a call on the rare path would make the compiler reload
 * the guest registers after every FMUL (about 2.5% of FAST wall time). */
SH4_INLINE float sh4_dn_tiny(uint32_t fpscr, double exact, float r) {
    /* only DN = 1 and RN round up to 2^-126; (2^24 - 1) * 2^-150 is the
     * halfway point below it (0x007FFFFF.8 rounds to even 0x00800000) */
    double m = exact < 0 ? -exact : exact;
    if ((fpscr & 0x00040003u) == 0x00040000u && m >= 0x1.fffffep-127 && m < 0x1p-126)
        return exact < 0 ? -0x1p-126f : 0x1p-126f;
    return r;
}
SH4_INLINE float sh4_fmac(sh4_ctx *c, float a, float b, float d) {
    double ab = (double)a * b;
    double r = ab + (double)d;
    if (SH4_UNLIKELY((sh4_dbits(r) & 0x1FFFFFFFu) == 0x10000000u) && (c->fpscr & 3u) != 1u)
        r = sh4_fmac_tie(ab, (double)d, r);
    float f = (float)r;
    if (SH4_UNLIKELY(f == 0.0f && r != 0.0)) f = sh4_dn_tiny(c->fpscr, r, f);
    return f;
}
/* a zero result from nonzero operands (an underflow) is rare; one from a
 * zero operand is common and needs no check (exact value 0) */
SH4_INLINE float sh4_fmul(sh4_ctx *c, float a, float b) {
    float r = a * b;
    if (SH4_UNLIKELY(r == 0.0f && a != 0.0f && b != 0.0f)) r = sh4_dn_tiny(c->fpscr, (double)a * b, r);
    return r;
}
SH4_INLINE float sh4_fdiv(sh4_ctx *c, float a, float b) {
    float r = a / b;
    if (SH4_UNLIKELY(r == 0.0f && a != 0.0f)) r = sh4_dn_tiny(c->fpscr, (double)a / b, r);
    return r;
}

/* FSRRA FRn (bits in, bits out): the hardware's cubic per mantissa node.
 * Special operands as the hardware with no trap taken (+-0 and denormals ->
 * +-inf, negative / -inf / NaN -> 0x7FBFFFFF, +inf -> +0). */
uint32_t sh4_fsrra(sh4_ctx *c, uint32_t x);
/* FSCA FPUL,DRn: FR[n] = sin, FR[n+1] = cos of FPUL[15:0] (2^16 = full
 * turn), from a table of the model's sine per rounding mode (helpers.c). */
extern const uint32_t *sh4_fsca_tab[2];
void sh4_fsca_init(void);
SH4_INLINE void sh4_fsca(sh4_ctx *c, int n) {
    const uint32_t *t = sh4_fsca_tab[SH4_RZ(c)];
    uint32_t a = c->fpul;
    if (SH4_UNLIKELY(!t)) { sh4_fsca_init(); t = sh4_fsca_tab[SH4_RZ(c)]; }
    c->fr[n].u = t[a & 0xFFFFu];
    c->fr[n + 1].u = t[(a + 0x4000u) & 0xFFFFu];
}

/* paired 64-bit fmov register access (SZ=1): odd specifier selects XD */
#define FPAIR(c, r) (((r) & 1) ? &(c)->xf[(r) & ~1] : &(c)->fr[(r)])

#ifdef __cplusplus
}
#endif
#endif
