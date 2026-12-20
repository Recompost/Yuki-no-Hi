/* AICA effect DSP (see aica_dsp.h for the data path and references). */
#include "aica_dsp.h"

#include <string.h>

/* sign-extend the low `bits` bits */
static inline int32_t sx(int32_t v, int bits) { return (int32_t)((uint32_t)v << (32 - bits)) >> (32 - bits); }

static inline int clz32(uint32_t x) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_clz(x);
#else
    int n = 0;
    while (!(x & 0x80000000u)) { x <<= 1; n++; }
    return n;
#endif
}

static inline uint16_t dsp_rd16(const uint8_t *regs, uint32_t o) { return (uint16_t)(regs[o] | regs[o + 1] << 8); }

void aica_dsp_init(aica_dsp *d) {
    memset(d, 0, sizeof *d);
    for (int i = 0; i < 128; i++) d->insn[i].nop = 1;
    d->rbmask = 0x1FFF;
}

void aica_dsp_set_ring(aica_dsp *d, uint16_t r) {
    d->rbp = (uint32_t)(r & 0xFFF) << 11;          /* RBP[22:11] */
    d->rbmask = (0x2000u << ((r >> 13) & 3)) - 1;  /* RBL: 8K/16K/32K/64K words */
}

void aica_dsp_load_program(aica_dsp *d, const uint8_t *regs) {
    for (int i = 0; i < 128; i++) d->coef[i] = (int16_t)dsp_rd16(regs, 0x3000 + 4 * i) >> 3;   /* COEF[15:3] */
    for (int i = 0; i < 64; i++) d->madrs[i] = dsp_rd16(regs, 0x3200 + 4 * i);
    d->last = 0;
    for (int s = 0; s < 128; s++) {
        uint32_t a = 0x3400 + 16 * s;
        uint64_t w = (uint64_t)dsp_rd16(regs, a) << 48 | (uint64_t)dsp_rd16(regs, a + 4) << 32 |
                     (uint64_t)dsp_rd16(regs, a + 8) << 16 | dsp_rd16(regs, a + 12);
        aica_dsp_insn *n = &d->insn[s];
        n->tra = (w >> 57) & 0x7F;
        n->twt = (w >> 56) & 1;
        n->twa = (w >> 49) & 0x7F;
        n->xsel = (w >> 47) & 1;
        n->ysel = (w >> 45) & 3;
        n->ira = (w >> 39) & 0x3F;
        n->iwt = (w >> 38) & 1;
        n->iwa = (w >> 33) & 0x1F;
        n->table = (w >> 31) & 1;
        n->mwt = (w >> 30) & 1;
        n->mrd = (w >> 29) & 1;
        n->ewt = (w >> 28) & 1;
        n->ewa = (w >> 24) & 0xF;
        n->adrl = (w >> 23) & 1;
        n->frcl = (w >> 22) & 1;
        n->shift = (w >> 20) & 3;
        n->yrl = (w >> 19) & 1;
        n->negb = (w >> 18) & 1;
        n->zero = (w >> 17) & 1;
        n->bsel = (w >> 16) & 1;
        n->nofl = (w >> 15) & 1;
        n->masa = (w >> 9) & 0x3F;
        n->adreb = (w >> 8) & 1;
        n->nxadr = (w >> 7) & 1;
        n->nop = w == 0;
        n->in_rd = n->ira < 0x32 ? n->ira : 0x32;
        n->in_wr = n->iwt ? n->iwa : 64;
        n->tw_and = n->twt ? 0x7F : 0;
        n->tw_off = n->twt ? 0 : 128;
        n->ef_wr = n->ewt ? n->ewa : 16;
        n->x2 = n->shift == 1 || n->shift == 2;
        n->sat = n->shift < 2;
        n->mem = n->mrd | n->mwt;
        n->zmask = n->zero ? 0 : -1;
        n->nmask = n->negb ? -1 : 0;
        if (w) d->last = s + 1;
    }
}

void aica_dsp_latch_mixs(aica_dsp *d) {
    for (int i = 0; i < 16; i++) {
        int32_t s = d->mixs_sum[i];
        /* the manual: "no overflow protect function" -- the 20-bit sum wraps */
        if (s != sx(s, 20)) d->mixs_wraps++;
        d->mixs[i] = sx(s, 20);
        d->mixs_in[i] = d->mixs[i] * 16;
        d->mixs_sum[i] = 0;
    }
}

/* ring buffer float: sign (bit 15), exponent (14:11) = number of leading
 * bits equal to the sign after bit 23 (at most 12), mantissa (10:0) = the 11
 * bits after those; the bit below the sign is implied (the inverse of the
 * sign) for exponents 0..11, and exponent 12+ holds the 11 low bits as is */
uint16_t aica_dsp_pack(int32_t v) {
    uint32_t u = (uint32_t)v & 0xFFFFFF;
    uint32_t sign = u >> 23;
    /* count bits 22, 21, ... equal to the sign bit (bit 23), at most 12 */
    uint32_t t = ((sign ? ~u : u) & 0x7FFFFF) << 9;
    unsigned e = t ? (unsigned)clz32(t) : 23;
    if (e > 12) e = 12;
    /* e < 12: bit 22-e is implied, keep bits 21-e..11-e; e = 12: bits 10..0 */
    uint32_t m = e < 12 ? (u << e) >> 11 : u;
    return (uint16_t)(sign << 15 | e << 11 | (m & 0x7FF));
}

int32_t aica_dsp_unpack(uint16_t f) {
    uint32_t sign = (uint32_t)f >> 15, e = ((uint32_t)f >> 11) & 15, m = f & 0x7FFu;
    uint32_t u = sign << 23 | m << 11;
    if (e < 12) u |= (sign ^ 1) << 22;  /* the implied bit after the sign run */
    else { u |= sign << 22; e = 11; }   /* 12..15: mantissa holds the low bits as is */
    return sx((int32_t)u, 24) >> e;
}

void aica_dsp_step(aica_dsp *d, uint8_t *ram, uint32_t ram_mask) {
    const unsigned mdec = d->mdec_ct;
    int32_t acc = d->acc, frc = d->frc, yreg = d->yreg;
    uint32_t adrs = d->adrs;
    for (int i = 0; i < 128; i++) {
        const aica_dsp_insn *n = &d->insn[i];
        if (n->nop) {
            /* all fields zero: X = B = TEMP[MDEC_CT], Y = FRC_REG; nothing is
             * written, only ACC moves (a run of these leaves the same ACC) */
            int32_t x = d->temp[mdec & 0x7F];
            acc = sx((int32_t)(((int64_t)x * frc) >> 12) + x, 26);
            if (i >= d->last) break;      /* the rest are no-ops too */
            continue;
        }
        /* INPUTS (MEMS / MIXS << 4 / EXTS << 8 / zero); IWT writes after the read */
        int32_t inputs = d->in[n->in_rd];
        d->in[n->in_wr] = d->mem_in[i & 3];

        int32_t t = d->temp[(n->tra + mdec) & 0x7F];
        int32_t b = ((n->bsel ? acc : t) & n->zmask ^ n->nmask) - n->nmask;   /* ZERO, NEGB */
        int32_t x = n->xsel ? inputs : t;
        const int32_t ys[4] = {frc, d->coef[i], yreg >> 11, (yreg >> 4) & 0xFFF};   /* FRC_REG, COEF, Y_REG[23:11], "0"|Y_REG[15:4] */
        int32_t y = ys[n->ysel];
        if (n->yrl) yreg = inputs;                    /* used from the next step */

        /* shifter on the previous step's sum: x1 / x2, saturated (SHFT 0, 1)
         * or truncated to 24 bits (SHFT 2, 3) */
        int32_t sh = acc << n->x2;
        if (n->sat) sh = sh > 0x7FFFFF ? 0x7FFFFF : sh < -0x800000 ? -0x800000 : sh;
        else sh = sx(sh, 24);

        acc = sx((int32_t)(((int64_t)x * y) >> 12) + b, 26);

        d->temp[((n->twa + mdec) & n->tw_and) | n->tw_off] = sh;
        d->efreg[n->ef_wr] = sh >> 8;
        if (n->frcl) frc = n->shift == 3 ? (sh & 0xFFF) : (sh >> 11);   /* interpolation mode: SFTREG[11:0] */
        if (n->mem) {
            uint32_t a = d->madrs[n->masa];
            if (n->adreb) a += adrs;
            if (n->nxadr) a++;
            if (n->table) a &= 0xFFFF;
            else a = (a + mdec) & d->rbmask;
            uint32_t ba = (d->rbp + a * 2) & ram_mask & ~1u;
            if (n->mrd) {
                int32_t m = (int16_t)(ram[ba] | ram[ba + 1] << 8);
                d->mem_in[(i + 2) & 3] = n->nofl ? m * 256 : aica_dsp_unpack((uint16_t)m);
            }
            if (n->mwt) {
                uint16_t m = n->nofl ? (uint16_t)(sh >> 8) : aica_dsp_pack(sh);
                ram[ba] = (uint8_t)m;
                ram[ba + 1] = (uint8_t)(m >> 8);
            }
        }
        if (n->adrl) adrs = (uint32_t)(n->shift == 3 ? sh >> 12 : inputs >> 16) & 0xFFF;
    }
    d->acc = acc;
    d->frc = frc;
    d->yreg = yreg;
    d->adrs = adrs;
    d->mdec_ct = (uint16_t)(mdec - 1);
}

int aica_dsp_state_ok(const aica_dsp *d) {
    if (d->last < 0 || d->last > 128) return 0;
    for (int i = 0; i < 128; i++) {
        const aica_dsp_insn *n = &d->insn[i];
        if (n->in_rd > 64 || n->in_wr > 64 || n->ef_wr > 16 || n->masa > 63 || n->ysel > 3 || n->x2 > 1) return 0;
        /* TEMP write slot ((TWA + MDEC_CT) & tw_and) | tw_off: 0..127, or 128 (dummy) */
        if (!((n->tw_and == 0x7F && n->tw_off == 0) || (n->tw_and == 0 && n->tw_off <= 128))) return 0;
    }
    return 1;
}

int aica_dsp_reg_read(const aica_dsp *d, uint32_t o, uint16_t *v) {
    if (o >= 0x4000 && o < 0x4400) {
        int32_t t = d->temp[(o - 0x4000) >> 3];
        *v = (uint16_t)((o & 4) ? (t >> 8) & 0xFFFF : t & 0xFF);
    } else if (o >= 0x4400 && o < 0x4500) {
        int32_t t = d->mems[(o - 0x4400) >> 3];
        *v = (uint16_t)((o & 4) ? (t >> 8) & 0xFFFF : t & 0xFF);
    } else if (o >= 0x4500 && o < 0x4580) {
        int32_t t = d->mixs[(o - 0x4500) >> 3];
        *v = (uint16_t)((o & 4) ? (t >> 4) & 0xFFFF : t & 0xF);
    } else if (o >= 0x4580 && o < 0x45C0) {
        *v = (uint16_t)d->efreg[(o - 0x4580) >> 2];
    } else if (o >= 0x45C0 && o < 0x45C8) {
        *v = (uint16_t)d->exts[(o - 0x45C0) >> 2];
    } else return 0;
    return 1;
}

int aica_dsp_reg_write(aica_dsp *d, uint32_t o, uint16_t v) {
    int32_t *p;
    if (o >= 0x4000 && o < 0x4400) p = &d->temp[(o - 0x4000) >> 3];
    else if (o >= 0x4400 && o < 0x4500) p = &d->mems[(o - 0x4400) >> 3];
    else if (o >= 0x4500 && o < 0x4580) return 1;      /* MIXS: test mode only */
    else if (o >= 0x4580 && o < 0x45C0) { d->efreg[(o - 0x4580) >> 2] = (int16_t)v; return 1; }
    else if (o >= 0x45C0 && o < 0x45C8) return 1;      /* EXTS: read only */
    else return 0;
    if (o & 4) *p = sx((*p & 0xFF) | (int32_t)v << 8, 24);
    else *p = sx((*p & ~0xFF) | (v & 0xFF), 24);
    return 1;
}
