/* ARM7DI instruction semantics, shared by the interpreter (arm7.c) and the
 * ahead-of-time translation of the sound driver (arm7x.c and the generated
 * arm7x_*.c).
 *
 * Ported from IllbleedRecomp (MIT License, Copyright (c) 2026 Illbleed
 * Recompiled), legacy/aica/arm7.cpp; see THIRD_PARTY_NOTICES.md.
 *
 * arm7_exec(a, addr, instr) is the body of one interpreter step: it executes
 * one fetched instruction (r[15] already advanced to addr + 4) and returns
 * its cycles.  The interpreter calls it with the word it fetched; translated
 * code calls it with the word as a compile-time constant, so the compiler
 * folds the decode away and both run exactly the same semantics and cycle
 * costs.
 *
 * Every store to sound RAM goes through A7_WATCH first: a store into a
 * watched word (an instruction word of the translated driver, or every word
 * in the lockstep check) calls arm7_watch_hit before it writes.
 */
#ifndef ARM7_EXEC_H
#define ARM7_EXEC_H

#include "arm7.h"

#include <string.h>

/* The hot helpers are forced inline (performance only; behaviour is
 * identical to stepping arm7_step). */
#if defined(_MSC_VER) && !defined(__clang__)
#define A7_INLINE static __forceinline
#else
#define A7_INLINE static inline __attribute__((always_inline))
#endif

/* The helpers that are only "static inline" may stay functions of their
 * own, one copy in every file that includes this header.  Each includer
 * names itself (ARM7_EXEC_TU: arm7.c, arm7x.c, the generated driver), and
 * the copies get its name as a suffix: no two functions of the linked game
 * may share a name (ld.lld 23's call-graph sort keys its order by symbol
 * name, so twins land wherever a heap address decides, and the exe differs
 * from link to link; docs/DEVELOPING.md "Reproducible builds"). */
#ifndef ARM7_EXEC_TU
#error "define ARM7_EXEC_TU (a short name for this file) before including arm7_exec.h"
#endif
#define A7_PASTE2(a, b) a##_##b
#define A7_PASTE(a, b) A7_PASTE2(a, b)
#define ror32 A7_PASTE(a7_ror32, ARM7_EXEC_TU)
#define arm7_bank_of A7_PASTE(arm7_bank_of, ARM7_EXEC_TU)
#define arm7_set_mode A7_PASTE(arm7_set_mode, ARM7_EXEC_TU)
#define arm7_set_cpsr_i A7_PASTE(arm7_set_cpsr_i, ARM7_EXEC_TU)
#define arm7_exception A7_PASTE(arm7_exception, ARM7_EXEC_TU)
#define arm7_popcount16 A7_PASTE(arm7_popcount16, ARM7_EXEC_TU)
#define arm7_mul_m A7_PASTE(arm7_mul_m, ARM7_EXEC_TU)
#define arm7_msr A7_PASTE(arm7_msr, ARM7_EXEC_TU)
#define arm7_undefined A7_PASTE(arm7_undefined, ARM7_EXEC_TU)

/* ---- store watch (arm7x.c) ---- */
typedef struct arm7_watch_t {
    uint32_t lo, span;      /* sound-RAM offsets [lo, lo + span) may be watched */
    const uint8_t *map;     /* one byte per word from lo: nonzero = watched */
} arm7_watch_t;
extern arm7_watch_t arm7_watch;
/* called before a store of `size` bytes at sound-RAM offset `off` into a watched word */
void arm7_watch_hit(uint32_t off, unsigned size);
/* set by arm7_watch_hit when the store hits a translated instruction word */
extern int arm7x_dirty;
/* translated code (arm7x.c): per image word its function while its chunk
 * matches sound RAM (else NULL), and per chunk whether it matches */
extern int (**arm7x_table)(arm7 *a, int spent, int cycles, int head);
extern uint8_t *arm7x_chunk_ok;
/* nesting of translated BL calls (C frames); past the cap a chunk returns to the dispatcher */
#define ARM7X_MAX_DEPTH 256
extern int arm7x_depth;

#define A7_WATCH(off, size) do { uint32_t w_ = (off) - arm7_watch.lo; \
        if (w_ < arm7_watch.span && arm7_watch.map[w_ >> 2]) arm7_watch_hit((off), (size)); } while (0)

/* ---- cycle costs (arm7.c sets the model) ----
 * In eighths of an ARM cycle (ARM7_COST_ONE; 512 cycles = 4096 per sample).
 * Each entry is (memory accesses x A + internal cycles x I) for its model;
 * see arm7_set_cost_model.  Charged per instruction exactly as before:
 * a false condition is one fetch; MUL's internal cycles depend on Rs. */
typedef struct arm7_costs {
    int cond_false, dp, dp_shift_reg, dp_pc, mrs, msr, branch;
    int ldr, ldr_l, ldr_pc, ldrh, ldrh_pc, str, strh;   /* ldr_l: LDR / LDRB of L (ARM7_REG_L) */
    int ldm, ldm_pc, stm, block_reg;           /* + block_reg per register */
    int mul, mla, mull, mlal, mul_m;           /* + mul_m per Rs multiplier step m (1-4) */
    int swp, swi, undef, fiq;
    int mul_sign;                              /* MUL / MLA: early exit on all-ones Rs too */
} arm7_costs;
extern arm7_costs arm7_cost;
#define ARM7_REG_L 0x00802D00u                 /* the AICA's L (latched FIQ level), ARM side */

static inline uint32_t ror32(uint32_t v, unsigned n) {
    n &= 31;
    return n ? (v >> n) | (v << (32 - n)) : v;
}

/* ---- memory ---- */
A7_INLINE uint32_t rd32(arm7 *a, uint32_t addr) {
    addr &= ~3u;
    if (addr < a->ram_limit) {
        uint32_t v;
        memcpy(&v, a->ram + (addr & a->ram_mask), 4);
        return v;
    }
    return a->bus.read32(a->bus.user, addr);
}
A7_INLINE uint16_t rd16(arm7 *a, uint32_t addr) {
    addr &= ~1u;
    if (addr < a->ram_limit) {
        uint16_t v;
        memcpy(&v, a->ram + (addr & a->ram_mask), 2);
        return v;
    }
    return a->bus.read16(a->bus.user, addr);
}
A7_INLINE uint8_t rd8(arm7 *a, uint32_t addr) {
    if (addr < a->ram_limit) return a->ram[addr & a->ram_mask];
    return a->bus.read8(a->bus.user, addr);
}
A7_INLINE void wr32(arm7 *a, uint32_t addr, uint32_t v) {
    addr &= ~3u;
    if (addr < a->ram_limit) {
        uint32_t off = addr & a->ram_mask;
        A7_WATCH(off, 4);
        memcpy(a->ram + off, &v, 4);
        return;
    }
    a->bus.write32(a->bus.user, addr, v);
}
A7_INLINE void wr16(arm7 *a, uint32_t addr, uint16_t v) {
    addr &= ~1u;
    if (addr < a->ram_limit) {
        uint32_t off = addr & a->ram_mask;
        A7_WATCH(off, 2);
        memcpy(a->ram + off, &v, 2);
        return;
    }
    a->bus.write16(a->bus.user, addr, v);
}
A7_INLINE void wr8(arm7 *a, uint32_t addr, uint8_t v) {
    if (addr < a->ram_limit) {
        uint32_t off = addr & a->ram_mask;
        A7_WATCH(off, 1);
        a->ram[off] = v;
        return;
    }
    a->bus.write8(a->bus.user, addr, v);
}
/* unaligned LDR rotates the addressed word (ARMv4) */
A7_INLINE uint32_t load32(arm7 *a, uint32_t addr) { return ror32(rd32(a, addr), (addr & 3u) * 8); }

/* ---- modes ---- */
static inline unsigned arm7_bank_of(uint32_t mode) {
    switch (mode & 0x1F) {
    case ARM7_FIQ: return 1;
    case ARM7_IRQ: return 2;
    case ARM7_SVC: return 3;
    case ARM7_ABT: return 4;
    case ARM7_UND: return 5;
    default: return 0;
    }
}

static inline void arm7_set_mode(arm7 *a, uint32_t mode) {
    uint32_t old = a->cpsr & 0x1F;
    mode &= 0x1F;
    unsigned ob = arm7_bank_of(old), nb = arm7_bank_of(mode);
    if (ob != nb) {
        a->bank13[ob][0] = a->r[13];
        a->bank13[ob][1] = a->r[14];
        a->r[13] = a->bank13[nb][0];
        a->r[14] = a->bank13[nb][1];
        a->spsr_bank[ob] = a->spsr;
        a->spsr = a->spsr_bank[nb];
    }
    int was_fiq = old == ARM7_FIQ, is_fiq = mode == ARM7_FIQ;
    if (was_fiq != is_fiq) {
        for (int i = 0; i < 5; i++) {
            if (was_fiq) { a->fiq8[i] = a->r[8 + i]; a->r[8 + i] = a->usr8[i]; }
            else { a->usr8[i] = a->r[8 + i]; a->r[8 + i] = a->fiq8[i]; }
        }
    }
    a->cpsr = (a->cpsr & ~0x1Fu) | mode;
}

/* arm7_set_cpsr (arm7.h), inline for the translated code */
static inline void arm7_set_cpsr_i(arm7 *a, uint32_t v) {
    arm7_set_mode(a, v & 0x1F);
    a->cpsr = v;
}

/* Condition codes as a table: bit (NZCV) of g_cond[cc] says whether
 * condition cc passes for that flag nibble (N=8 Z=4 C=2 V=1).
 *   EQ Z, NE !Z, CS C, CC !C, MI N, PL !N, VS V, VC !V, HI C&&!Z, LS !C||Z,
 *   GE N==V, LT N!=V, GT !Z&&N==V, LE Z||N!=V, AL, NV (never) */
A7_INLINE int arm7_condition(uint32_t cpsr, uint32_t c) {
    static const uint16_t cond[16] = {
        0xF0F0, 0x0F0F, 0xCCCC, 0x3333, 0xFF00, 0x00FF, 0xAAAA, 0x5555,
        0x0C0C, 0xF3F3, 0xAA55, 0x55AA, 0x0A05, 0xF5FA, 0xFFFF, 0x0000};
    return (cond[c & 15] >> (cpsr >> 28)) & 1;
}

static inline void arm7_exception(arm7 *a, uint32_t mode, uint32_t vector, uint32_t ret, int disable_fiq) {
    uint32_t saved = a->cpsr;
    arm7_set_mode(a, mode);
    a->spsr = saved;
    a->r[14] = ret;
    a->cpsr |= ARM7_I;
    if (disable_fiq) a->cpsr |= ARM7_F;
    a->r[15] = vector;
}

/* register read where PC reads as instruction address + pc_off (8, or 12 for
 * register-specified shifts and STR sources) */
A7_INLINE uint32_t reg(const arm7 *a, unsigned n, uint32_t pc_off) {
    return n == 15 ? a->r[15] - 4 + pc_off : a->r[n];
}

A7_INLINE uint32_t shifter(arm7 *a, uint32_t instr, int *carry, int *cycles) {
    *carry = (a->cpsr & ARM7_C) != 0;
    if (instr & (1u << 25)) {
        unsigned rot = ((instr >> 8) & 15) * 2;
        uint32_t v = ror32(instr & 255, rot);
        if (rot) *carry = (int)(v >> 31);
        return v;
    }
    unsigned rm = instr & 15, type = (instr >> 5) & 3;
    int by_reg = (instr & 16) != 0;
    uint32_t v = reg(a, rm, by_reg ? 12 : 8);
    unsigned amount;
    if (by_reg) { amount = a->r[(instr >> 8) & 15] & 255; *cycles += arm7_cost.dp_shift_reg; }
    else amount = (instr >> 7) & 31;
    switch (type) {
    case 0: /* LSL */
        if (amount == 0) return v;
        if (amount < 32) { *carry = (v >> (32 - amount)) & 1; return v << amount; }
        *carry = amount == 32 ? (int)(v & 1) : 0;
        return 0;
    case 1: /* LSR */
        if (!by_reg && amount == 0) amount = 32;
        if (amount == 0) return v;
        if (amount < 32) { *carry = (v >> (amount - 1)) & 1; return v >> amount; }
        *carry = amount == 32 ? (int)(v >> 31) : 0;
        return 0;
    case 2: /* ASR */
        if (!by_reg && amount == 0) amount = 32;
        if (amount == 0) return v;
        if (amount < 32) { *carry = (v >> (amount - 1)) & 1; return (uint32_t)((int32_t)v >> amount); }
        *carry = (int)(v >> 31);
        return *carry ? 0xFFFFFFFFu : 0;
    default: /* ROR / RRX */
        if (!by_reg && amount == 0) {
            uint32_t out = ((uint32_t)*carry << 31) | (v >> 1);
            *carry = v & 1;
            return out;
        }
        if (amount == 0) return v;
        if ((amount & 31) == 0) { *carry = (int)(v >> 31); return v; }
        v = ror32(v, amount);
        *carry = (int)(v >> 31);
        return v;
    }
}

A7_INLINE int data_processing(arm7 *a, uint32_t instr) {
    int cycles = arm7_cost.dp, carry;
    uint32_t op2 = shifter(a, instr, &carry, &cycles);
    unsigned op = (instr >> 21) & 15, rd = (instr >> 12) & 15;
    int s = (instr & (1u << 20)) != 0;
    uint32_t x = reg(a, (instr >> 16) & 15, (instr & 0x02000010u) == 0x10u ? 12 : 8);
    uint32_t result = 0, cin = (a->cpsr & ARM7_C) ? 1u : 0u;
    int arith = 0, overflow = 0, cout = carry;
#define ADD3(p, q, ci) do { uint32_t p_ = (p), q_ = (q); uint64_t w_ = (uint64_t)p_ + q_ + (ci); \
        result = (uint32_t)w_; cout = (int)(w_ >> 32); \
        overflow = (int)(((~(p_ ^ q_)) & (p_ ^ result)) >> 31); arith = 1; } while (0)
    switch (op) {
    case 0: case 8: result = x & op2; break;          /* AND TST */
    case 1: case 9: result = x ^ op2; break;          /* EOR TEQ */
    case 2: case 10: ADD3(x, ~op2, 1); break;         /* SUB CMP */
    case 3: ADD3(op2, ~x, 1); break;                  /* RSB */
    case 4: case 11: ADD3(x, op2, 0); break;          /* ADD CMN */
    case 5: ADD3(x, op2, cin); break;                 /* ADC */
    case 6: ADD3(x, ~op2, cin); break;                /* SBC */
    case 7: ADD3(op2, ~x, cin); break;                /* RSC */
    case 12: result = x | op2; break;                 /* ORR */
    case 13: result = op2; break;                     /* MOV */
    case 14: result = x & ~op2; break;                /* BIC */
    default: result = ~op2; break;                    /* MVN */
    }
#undef ADD3
    int test = op >= 8 && op <= 11;
    if (s) {
        if (rd == 15 && !test) {
            arm7_set_cpsr_i(a, a->spsr);
        } else {
            uint32_t f = a->cpsr & ~(ARM7_N | ARM7_Z | ARM7_C | ARM7_V);
            if (result >> 31) f |= ARM7_N;
            if (result == 0) f |= ARM7_Z;
            if (cout) f |= ARM7_C;
            if (arith ? overflow : (a->cpsr & ARM7_V) != 0) f |= ARM7_V;
            a->cpsr = f;
        }
    }
    if (!test) {
        if (rd == 15) { a->r[15] = result & ~3u; cycles += arm7_cost.dp_pc; }
        else a->r[rd] = result;
    }
    return cycles;
}

A7_INLINE int single_transfer(arm7 *a, uint32_t instr) {
    int regoff = (instr & (1u << 25)) != 0, pre = (instr & (1u << 24)) != 0;
    int up = (instr & (1u << 23)) != 0, byte = (instr & (1u << 22)) != 0;
    int wb = (instr & (1u << 21)) != 0, load = (instr & (1u << 20)) != 0;
    unsigned rn = (instr >> 16) & 15, rd = (instr >> 12) & 15;
    uint32_t offset;
    if (regoff) {
        /* register offset: immediate-shifted Rm (bit 25 inverted vs data processing) */
        int c, cy = 0;
        offset = shifter(a, instr & ~(1u << 25) & ~16u, &c, &cy);
    } else offset = instr & 0xFFF;
    uint32_t base = reg(a, rn, 8);
    uint32_t moved = up ? base + offset : base - offset;
    uint32_t addr = pre ? moved : base;
    if (load) {
        uint32_t v = byte ? rd8(a, addr) : load32(a, addr);
        if (!pre || wb) a->r[rn] = moved;
        if (rd == 15) { a->r[15] = v & ~3u; return arm7_cost.ldr_pc; }
        a->r[rd] = v;
        return (addr & ~3u) == ARM7_REG_L ? arm7_cost.ldr_l : arm7_cost.ldr;
    }
    uint32_t v = reg(a, rd, 12);
    if (byte) wr8(a, addr, (uint8_t)v);
    else wr32(a, addr, v);
    if (!pre || wb) a->r[rn] = moved;
    return arm7_cost.str;
}

A7_INLINE int halfword_transfer(arm7 *a, uint32_t instr) {
    int pre = (instr & (1u << 24)) != 0, up = (instr & (1u << 23)) != 0;
    int imm = (instr & (1u << 22)) != 0, wb = (instr & (1u << 21)) != 0;
    int load = (instr & (1u << 20)) != 0;
    unsigned rn = (instr >> 16) & 15, rd = (instr >> 12) & 15, sh = (instr >> 5) & 3;
    uint32_t offset = imm ? (((instr >> 4) & 0xF0) | (instr & 15)) : a->r[instr & 15];
    uint32_t base = reg(a, rn, 8);
    uint32_t moved = up ? base + offset : base - offset;
    uint32_t addr = pre ? moved : base;
    if (load) {
        uint32_t v;
        if (sh == 1) v = rd16(a, addr);
        else if (sh == 2) v = (uint32_t)(int32_t)(int8_t)rd8(a, addr);
        else v = (uint32_t)(int32_t)(int16_t)rd16(a, addr);
        if (!pre || wb) a->r[rn] = moved;
        if (rd == 15) { a->r[15] = v & ~3u; return arm7_cost.ldrh_pc; }
        a->r[rd] = v;
        return arm7_cost.ldrh;
    }
    if (sh == 1) wr16(a, addr, (uint16_t)reg(a, rd, 12));
    if (!pre || wb) a->r[rn] = moved;
    return arm7_cost.strh;
}

static inline unsigned arm7_popcount16(uint32_t x) {
    unsigned n = 0;
    for (; x; x &= x - 1) n++;
    return n;
}

A7_INLINE int block_transfer(arm7 *a, uint32_t instr) {
    int pre = (instr & (1u << 24)) != 0, up = (instr & (1u << 23)) != 0;
    int user = (instr & (1u << 22)) != 0, wb = (instr & (1u << 21)) != 0;
    int load = (instr & (1u << 20)) != 0;
    unsigned rn = (instr >> 16) & 15;
    uint32_t list = instr & 0xFFFF;
    unsigned count = list ? arm7_popcount16(list) : 16;
    uint32_t base = a->r[rn];
    uint32_t start = up ? base : base - 4 * count;
    if (pre == up) start += 4;
    uint32_t final = up ? base + 4 * count : base - 4 * count;
    /* S bit without PC in a load, or any store: transfer user-bank registers */
    int user_bank = user && !(load && (list & 0x8000));
    uint32_t mode = a->cpsr & 0x1F;
    if (user_bank) arm7_set_mode(a, ARM7_USR);
    uint32_t addr = start;
    if (load) {
        if (wb) a->r[rn] = final;
        for (unsigned i = 0; i < 16; i++) {
            if (!(list & (1u << i))) continue;
            uint32_t v = rd32(a, addr);
            addr += 4;
            if (i == 15) {
                a->r[15] = v & ~3u;
                if (user) arm7_set_cpsr_i(a, a->spsr);
            } else a->r[i] = v;
        }
    } else {
        int first = 1;
        for (unsigned i = 0; i < 16; i++) {
            if (!(list & (1u << i))) continue;
            uint32_t v = i == 15 ? a->r[15] + 8 : a->r[i];
            if (i == rn && !first && wb) v = final;
            wr32(a, addr, v);
            addr += 4;
            first = 0;
        }
        if (wb) a->r[rn] = final;
    }
    if (user_bank) arm7_set_mode(a, mode);
    return (load ? arm7_cost.ldm + ((list & 0x8000) ? arm7_cost.ldm_pc : 0) : arm7_cost.stm)
           + (int)count * arm7_cost.block_reg;
}

/* multiplier steps by Rs (ARM7: 8 bits per internal cycle, early exit when the
 * rest is all zeros, or all ones when `sign`: SMULL / SMLAL, and MUL / MLA
 * under the current model; the console's MUL exits on zeros only, probe
 * disc 10 MUL_NEG1) */
static inline int arm7_mul_m(uint32_t rs, int sign) {
    if (sign && (rs >> 31)) rs = ~rs;
    return rs < 0x100u ? 1 : rs < 0x10000u ? 2 : rs < 0x1000000u ? 3 : 4;
}

A7_INLINE int multiply(arm7 *a, uint32_t instr) {
    unsigned rd = (instr >> 16) & 15, rn = (instr >> 12) & 15, rs = (instr >> 8) & 15, rm = instr & 15;
    int cost = arm7_cost.mul + ((instr & (1u << 21)) ? arm7_cost.mla : 0) +
               arm7_mul_m(a->r[rs], arm7_cost.mul_sign) * arm7_cost.mul_m;
    uint32_t result = a->r[rm] * a->r[rs];
    if (instr & (1u << 21)) result += a->r[rn];
    a->r[rd] = result;
    if (instr & (1u << 20))
        a->cpsr = (a->cpsr & ~(ARM7_N | ARM7_Z)) | ((result >> 31) ? ARM7_N : 0) | (result ? 0 : ARM7_Z);
    return cost;
}

A7_INLINE int multiply_long(arm7 *a, uint32_t instr) {
    unsigned hi = (instr >> 16) & 15, lo = (instr >> 12) & 15, rs = (instr >> 8) & 15, rm = instr & 15;
    int sign = (instr & (1u << 22)) != 0, acc = (instr & (1u << 21)) != 0;
    int cost = arm7_cost.mull + (acc ? arm7_cost.mlal : 0) + arm7_mul_m(a->r[rs], sign) * arm7_cost.mul_m;
    uint64_t result = sign ? (uint64_t)((int64_t)(int32_t)a->r[rm] * (int64_t)(int32_t)a->r[rs])
                           : (uint64_t)a->r[rm] * a->r[rs];
    if (acc) result += ((uint64_t)a->r[hi] << 32) | a->r[lo];
    a->r[lo] = (uint32_t)result;
    a->r[hi] = (uint32_t)(result >> 32);
    if (instr & (1u << 20))
        a->cpsr = (a->cpsr & ~(ARM7_N | ARM7_Z)) | ((result >> 63) ? ARM7_N : 0) | (result ? 0 : ARM7_Z);
    return cost;
}

static inline int arm7_msr(arm7 *a, uint32_t instr) {
    uint32_t value = (instr & (1u << 25)) ? ror32(instr & 255, ((instr >> 8) & 15) * 2) : a->r[instr & 15];
    uint32_t mask = 0;
    if (instr & (1u << 19)) mask |= 0xFF000000u;
    if (instr & (1u << 16)) mask |= 0x000000FFu;
    if ((a->cpsr & 0x1F) == ARM7_USR) mask &= 0xFF000000u;
    if (instr & (1u << 22)) a->spsr = (a->spsr & ~mask) | (value & mask);
    else arm7_set_cpsr_i(a, (a->cpsr & ~mask) | (value & mask));
    return arm7_cost.msr;
}

A7_INLINE int swp(arm7 *a, uint32_t instr) {
    unsigned rn = (instr >> 16) & 15, rd = (instr >> 12) & 15, rm = instr & 15;
    uint32_t ad = a->r[rn], src = a->r[rm];
    if (instr & (1u << 22)) { uint8_t old = rd8(a, ad); wr8(a, ad, (uint8_t)src); a->r[rd] = old; }
    else { uint32_t old = load32(a, ad); wr32(a, ad, src); a->r[rd] = old; }
    return arm7_cost.swp;
}

static inline int arm7_undefined(arm7 *a) {
    a->undefined++;
    arm7_exception(a, ARM7_UND, 0x04, a->r[15], 0);
    return arm7_cost.undef;
}

/* One fetched instruction at `addr` (r[15] already = addr + 4); returns its
 * cost (arm7_cost).  Decodes by instruction class (bits 27:25) first.  Every special
 * encoding (MUL/MLA, long multiplies, SWP, halfword transfers, MRS, MSR
 * register) lives in class 000 and MSR immediate in class 001, so testing
 * them only there, in the original order, decodes exactly as before. */
A7_INLINE int arm7_exec(arm7 *a, uint32_t addr, uint32_t instr) {
    if (!arm7_condition(a->cpsr, instr >> 28)) return arm7_cost.cond_false;
    switch ((instr >> 25) & 7) {
    case 0:
        if ((instr & 0x90u) == 0x90u) {   /* bit 7 and bit 4: multiply/SWP/halfword space */
            if ((instr & 0x0FC000F0u) == 0x00000090u) return multiply(a, instr);
            if ((instr & 0x0F8000F0u) == 0x00800090u) return multiply_long(a, instr);
            if ((instr & 0x0FB00FF0u) == 0x01000090u) return swp(a, instr);
            if (instr & 0x60u) return halfword_transfer(a, instr);
        }
        if ((instr & 0x0FBF0FFFu) == 0x010F0000u) { /* MRS */
            a->r[(instr >> 12) & 15] = (instr & (1u << 22)) ? a->spsr : a->cpsr;
            return arm7_cost.mrs;
        }
        if ((instr & 0x0FB0FFF0u) == 0x0120F000u) return arm7_msr(a, instr);
        return data_processing(a, instr);
    case 1:
        if ((instr & 0x0FB0F000u) == 0x0320F000u) return arm7_msr(a, instr);
        return data_processing(a, instr);
    case 2: case 3:
        if ((instr & 0x02000010u) == 0x02000010u) return arm7_undefined(a);   /* undefined space */
        return single_transfer(a, instr);
    case 4: return block_transfer(a, instr);
    case 5: {
        int32_t offset = (int32_t)(instr << 8) >> 6;
        if (instr & (1u << 24)) a->r[14] = a->r[15];
        a->r[15] = (uint32_t)((int32_t)(addr + 8) + offset);
        return arm7_cost.branch;
    }
    case 7:
        if (instr & (1u << 24)) { arm7_exception(a, ARM7_SVC, 0x08, a->r[15], 0); return arm7_cost.swi; }
        /* fallthrough */
    default:
        return arm7_undefined(a);
    }
}

#endif
