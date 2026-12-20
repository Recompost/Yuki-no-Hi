/* AICA effect DSP: the 128-step microprogram that runs once per output
 * sample (reverb, delay, chorus...).
 *
 * Written from the hardware description, not ported: Yamaha "AICA (FQ8005)
 * Sound-block User's Manual" (DSP block diagram, MPRO field definitions,
 * memory access timing, ring buffer), Neill Corlett's AICA notes (MPRO bit
 * layout, float format), and the behaviour of Neill Corlett's yam.c and
 * MAME's aicadsp.cpp (BSD-3-Clause, ElSemi / Deunan Knute / R. Belmont);
 * no code was copied.  See THIRD_PARTY_NOTICES.md.
 *
 * Data path per step (the manual's block diagram; "1D" = 1-step delay):
 *   INPUTS  = MEMS[IRA] (24 bit) | MIXS[IRA-0x20] << 4 (20 bit) | EXTS << 8
 *   B       = ZERO ? 0 : +-(BSEL ? ACC : TEMP[TRA + MDEC_CT])
 *   X       = XSEL ? INPUTS : TEMP[TRA + MDEC_CT]
 *   Y       = FRC_REG | COEF[step] | Y_REG[23:11] | Y_REG[15:4]
 *   SHIFTED = SHIFTER(ACC of the previous step)            (adder output 1D)
 *   ACC     = (X * Y >> 12) + B                            (26 bit)
 *   TEMP/EFREG/FRC_REG/ADRS_REG/ring-buffer writes take SHIFTED.
 *   MRD at step i: sound memory is read (converted with that step's NOFL)
 *   and IWT at step i + 2 stores it in MEMS; MWT writes SHIFTED.
 *   Within a step, reads happen before writes (MEMS, TEMP).
 * The pipeline registers (ACC, FRC_REG, Y_REG, ADRS_REG, the memory read
 * latches) carry over from one sample to the next.
 *
 * MIXS is double-buffered on the chip (one area sums the channels, the
 * other holds the previous sample's sum for the DSP), so the program sees
 * the channels one sample late.
 */
#ifndef AICA_DSP_H
#define AICA_DSP_H

#include <stdint.h>

typedef struct aica_dsp_insn {
    uint8_t tra, twa, twt;
    uint8_t xsel, ysel, ira, iwt, iwa;
    uint8_t table, mwt, mrd, ewt, ewa;
    uint8_t adrl, frcl, shift, yrl, negb, zero, bsel;
    uint8_t nofl, masa, adreb, nxadr;
    uint8_t nop;                /* the all-zero instruction */
    /* pre-decoded for the interpreter */
    uint8_t in_rd;              /* index into aica_dsp.in[] (IRA; 0x32+ reads a zero slot) */
    uint8_t in_wr;              /* IWT ? IWA : the dummy slot */
    uint8_t tw_and, tw_off;     /* TEMP write slot: (TWA + MDEC_CT) & 0x7F if TWT, else 128 (dummy) */
    uint8_t ef_wr;              /* EWT ? EWA : 16 (the dummy EFREG slot) */
    uint8_t x2, sat, mem;       /* shifter x2, saturation; MRD|MWT */
    int32_t zmask, nmask;       /* B = ((BSEL ? ACC : TEMP) & zmask ^ nmask) - nmask */
} aica_dsp_insn;

typedef struct aica_dsp {
    /* program, decoded from the register file */
    aica_dsp_insn insn[128];
    int32_t coef[128];          /* COEF[15:3], sign-extended (13 bit) */
    uint16_t madrs[64];
    int last;                   /* 1 + index of the last non-zero step (0: empty program) */
    /* data */
    int32_t temp[129];          /* 24 bit, sign-extended; [128] takes writes with TWT = 0 */
    /* INPUTS as the program sees them: MEMS (24 bit), MIXS << 4, EXTS << 8,
     * zero slots for IRA 0x32-0x3F, [64] takes writes with IWT = 0 */
    union {
        int32_t in[65];
        struct { int32_t mems[32], mixs_in[16], exts_in[2], in_zero[14], in_dummy; };
    };
    int32_t mixs[16];           /* 20 bit: the previous sample's sums (what the DSP reads) */
    int32_t mixs_sum[16];       /* the current sample's sums (written by the channels) */
    int32_t exts[2];            /* 16 bit (CD-DA in; zero here) */
    int32_t efreg[17];          /* 16 bit; [16] takes writes with EWT = 0 */
    /* pipeline registers */
    int32_t acc;                /* 26 bit */
    int32_t frc;                /* FRC_REG, 13 bit */
    int32_t yreg;               /* Y_REG = INPUTS[23:4] (kept as the 24-bit INPUTS) */
    uint32_t adrs;              /* ADRS_REG, 12 bit */
    int32_t mem_in[4];          /* memory reads in flight, by step & 3 */
    uint16_t mdec_ct;
    uint32_t rbp;               /* ring buffer base, byte address */
    uint32_t rbmask;            /* ring buffer length - 1, words */
    /* stats */
    uint64_t mixs_wraps;        /* MIXS sums that went past 20 bits */
} aica_dsp;

void aica_dsp_init(aica_dsp *d);
/* decode COEF (0x3000), MADRS (0x3200) and MPRO (0x3400) from the AICA
 * register file image (16-bit registers on 32-bit strides, little endian) */
void aica_dsp_load_program(aica_dsp *d, const uint8_t *regs);
/* RBP/RBL from common register 0x2804 */
void aica_dsp_set_ring(aica_dsp *d, uint16_t reg2804);
/* end of a sample's channel sums: MIXS <- the sums (wrapped to 20 bits) */
void aica_dsp_latch_mixs(aica_dsp *d);
/* one sample: runs the 128 steps against sound RAM (mask = size - 1) */
void aica_dsp_step(aica_dsp *d, uint8_t *ram, uint32_t ram_mask);

/* 24-bit linear <-> the ring buffer's 16-bit float (sign, 4-bit exponent, 11-bit mantissa) */
uint16_t aica_dsp_pack(int32_t v);
int32_t aica_dsp_unpack(uint16_t f);
/* 1 if the decoded program's array indexes are in range (a loaded save state) */
int aica_dsp_state_ok(const aica_dsp *d);

/* register-file view of TEMP (0x4000), MEMS (0x4400), MIXS (0x4500),
 * EFREG (0x4580), EXTS (0x45C0); o = offset in the AICA register space */
int aica_dsp_reg_read(const aica_dsp *d, uint32_t o, uint16_t *v);
int aica_dsp_reg_write(aica_dsp *d, uint32_t o, uint16_t v);

static inline void aica_dsp_send(aica_dsp *d, unsigned isel, int32_t v) { d->mixs_sum[isel & 15] += v; }

#endif
