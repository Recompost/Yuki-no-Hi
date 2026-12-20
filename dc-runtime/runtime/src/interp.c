/* SH-4 interpreter fallback for code the translator did not discover.
 *
 * Semantics are those of recomp/emit.py, instruction by instruction (the
 * per-op comments name the emit.py form), using the same helpers from sh4.h
 * and helpers.c, so interpreted and translated code agree bit for bit.  The
 * decoder is built from a copy of recomp/sh4/decode.py's PATTERNS table with
 * the same "most specific pattern first" rule; tests/difftest checks the two
 * tables agree on all 65536 opcodes.
 *
 * Control flow follows the generated code's model (a guest function is a C
 * function):
 *   - bt/bf/bt.s/bf.s/bra: branch within this invocation
 *   - bsr/bsrf/jsr: PR = return address, delay slot, then call the target
 *     (translated -> natively; otherwise sh4_call, which interprets it
 *     nested or handles BIOS syscalls); continue after the slot
 *   - jmp/braf: delay slot, then tail-call a translated target and return,
 *     or keep interpreting at the target if it is interpretable RAM, or hand
 *     it to sh4_call and return
 *   - rts: delay slot, return;  rte: delay slot, sh4_rte, return
 * Timing: SH4_TICK(c, 1) per instruction, 2 for a delayed branch together
 * with its slot (emit.py's block_len); SH4_POLL on entry and on each taken
 * branch to an address <= the branch (loop headers).
 *
 * "Decode cache": decoding is a lookup in a 65536-entry table indexed by the
 * opcode word, built once.  The opcode is re-read from guest memory for every
 * instruction, so code the game overwrites is always executed as it is now
 * (no invalidation needed).
 */
#include "sh4interp.h"
#include "sh4.h"
#include "sh4rt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- opcode table (copy of recomp/sh4/decode.py PATTERNS, same order) ---- */
#define SH4_OPS(X) \
    X(nop,          "0000000000001001", "") \
    X(rts,          "0000000000001011", "DBX") \
    X(clrt,         "0000000000001000", "") \
    X(sett,         "0000000000011000", "") \
    X(clrmac,       "0000000000101000", "") \
    X(clrs,         "0000000001001000", "") \
    X(sets,         "0000000001011000", "") \
    X(div0u,        "0000000000011001", "") \
    X(sleep,        "0000000000011011", "") \
    X(rte,          "0000000000101011", "DBX") \
    X(ldtlb,        "0000000000111000", "") \
    X(frchg,        "1111101111111101", "") \
    X(fschg,        "1111001111111101", "") \
    X(stc_sr,       "0000nnnn00000010", "") \
    X(stc_gbr,      "0000nnnn00010010", "") \
    X(stc_vbr,      "0000nnnn00100010", "") \
    X(stc_ssr,      "0000nnnn00110010", "") \
    X(stc_spc,      "0000nnnn01000010", "") \
    X(stc_sgr,      "0000nnnn00111010", "") \
    X(stc_dbr,      "0000nnnn11111010", "") \
    X(stc_bank,     "0000nnnn1mmm0010", "") \
    X(bsrf,         "0000nnnn00000011", "DCX") \
    X(braf,         "0000nnnn00100011", "DBX") \
    X(pref,         "0000nnnn10000011", "") \
    X(ocbi,         "0000nnnn10010011", "") \
    X(ocbp,         "0000nnnn10100011", "") \
    X(ocbwb,        "0000nnnn10110011", "") \
    X(movca_l,      "0000nnnn11000011", "") \
    X(movb_s_r0,    "0000nnnnmmmm0100", "") \
    X(movw_s_r0,    "0000nnnnmmmm0101", "") \
    X(movl_s_r0,    "0000nnnnmmmm0110", "") \
    X(mul_l,        "0000nnnnmmmm0111", "") \
    X(sts_mach,     "0000nnnn00001010", "") \
    X(sts_macl,     "0000nnnn00011010", "") \
    X(sts_pr,       "0000nnnn00101010", "") \
    X(sts_fpul,     "0000nnnn01011010", "") \
    X(sts_fpscr,    "0000nnnn01101010", "") \
    X(movb_l_r0,    "0000nnnnmmmm1100", "") \
    X(movw_l_r0,    "0000nnnnmmmm1101", "") \
    X(movl_l_r0,    "0000nnnnmmmm1110", "") \
    X(mac_l,        "0000nnnnmmmm1111", "") \
    X(movt,         "0000nnnn00101001", "") \
    X(movl_s_disp,  "0001nnnnmmmmdddd", "") \
    X(movb_s,       "0010nnnnmmmm0000", "") \
    X(movw_s,       "0010nnnnmmmm0001", "") \
    X(movl_s,       "0010nnnnmmmm0010", "") \
    X(movb_s_dec,   "0010nnnnmmmm0100", "") \
    X(movw_s_dec,   "0010nnnnmmmm0101", "") \
    X(movl_s_dec,   "0010nnnnmmmm0110", "") \
    X(div0s,        "0010nnnnmmmm0111", "") \
    X(tst,          "0010nnnnmmmm1000", "") \
    X(and,          "0010nnnnmmmm1001", "") \
    X(xor,          "0010nnnnmmmm1010", "") \
    X(or,           "0010nnnnmmmm1011", "") \
    X(cmp_str,      "0010nnnnmmmm1100", "") \
    X(xtrct,        "0010nnnnmmmm1101", "") \
    X(mulu_w,       "0010nnnnmmmm1110", "") \
    X(muls_w,       "0010nnnnmmmm1111", "") \
    X(cmp_eq,       "0011nnnnmmmm0000", "") \
    X(cmp_hs,       "0011nnnnmmmm0010", "") \
    X(cmp_ge,       "0011nnnnmmmm0011", "") \
    X(div1,         "0011nnnnmmmm0100", "") \
    X(dmulu_l,      "0011nnnnmmmm0101", "") \
    X(cmp_hi,       "0011nnnnmmmm0110", "") \
    X(cmp_gt,       "0011nnnnmmmm0111", "") \
    X(sub,          "0011nnnnmmmm1000", "") \
    X(subc,         "0011nnnnmmmm1010", "") \
    X(subv,         "0011nnnnmmmm1011", "") \
    X(add,          "0011nnnnmmmm1100", "") \
    X(dmuls_l,      "0011nnnnmmmm1101", "") \
    X(addc,         "0011nnnnmmmm1110", "") \
    X(addv,         "0011nnnnmmmm1111", "") \
    X(shll,         "0100nnnn00000000", "") \
    X(shlr,         "0100nnnn00000001", "") \
    X(stsl_mach,    "0100nnnn00000010", "") \
    X(stcl_sr,      "0100nnnn00000011", "") \
    X(rotl,         "0100nnnn00000100", "") \
    X(rotr,         "0100nnnn00000101", "") \
    X(ldsl_mach,    "0100nnnn00000110", "") \
    X(ldcl_sr,      "0100nnnn00000111", "") \
    X(shll2,        "0100nnnn00001000", "") \
    X(shlr2,        "0100nnnn00001001", "") \
    X(lds_mach,     "0100nnnn00001010", "") \
    X(jsr,          "0100nnnn00001011", "DCX") \
    X(ldc_sr,       "0100nnnn00001110", "") \
    X(dt,           "0100nnnn00010000", "") \
    X(cmp_pz,       "0100nnnn00010001", "") \
    X(stsl_macl,    "0100nnnn00010010", "") \
    X(stcl_gbr,     "0100nnnn00010011", "") \
    X(cmp_pl,       "0100nnnn00010101", "") \
    X(ldsl_macl,    "0100nnnn00010110", "") \
    X(ldcl_gbr,     "0100nnnn00010111", "") \
    X(shll8,        "0100nnnn00011000", "") \
    X(shlr8,        "0100nnnn00011001", "") \
    X(lds_macl,     "0100nnnn00011010", "") \
    X(tas_b,        "0100nnnn00011011", "") \
    X(ldc_gbr,      "0100nnnn00011110", "") \
    X(shal,         "0100nnnn00100000", "") \
    X(shar,         "0100nnnn00100001", "") \
    X(stsl_pr,      "0100nnnn00100010", "") \
    X(stcl_vbr,     "0100nnnn00100011", "") \
    X(rotcl,        "0100nnnn00100100", "") \
    X(rotcr,        "0100nnnn00100101", "") \
    X(ldsl_pr,      "0100nnnn00100110", "") \
    X(ldcl_vbr,     "0100nnnn00100111", "") \
    X(shll16,       "0100nnnn00101000", "") \
    X(shlr16,       "0100nnnn00101001", "") \
    X(lds_pr,       "0100nnnn00101010", "") \
    X(jmp,          "0100nnnn00101011", "DBX") \
    X(ldc_vbr,      "0100nnnn00101110", "") \
    X(stcl_sgr,     "0100nnnn00110010", "") \
    X(stcl_ssr,     "0100nnnn00110011", "") \
    X(ldcl_ssr,     "0100nnnn00110111", "") \
    X(ldc_ssr,      "0100nnnn00111110", "") \
    X(stcl_spc,     "0100nnnn01000011", "") \
    X(ldcl_spc,     "0100nnnn01000111", "") \
    X(ldc_spc,      "0100nnnn01001110", "") \
    X(stsl_fpul,    "0100nnnn01010010", "") \
    X(ldsl_fpul,    "0100nnnn01010110", "") \
    X(lds_fpul,     "0100nnnn01011010", "") \
    X(stsl_fpscr,   "0100nnnn01100010", "") \
    X(ldsl_fpscr,   "0100nnnn01100110", "") \
    X(lds_fpscr,    "0100nnnn01101010", "") \
    X(stcl_dbr,     "0100nnnn11110010", "") \
    X(ldcl_dbr,     "0100nnnn11110110", "") \
    X(ldc_dbr,      "0100nnnn11111010", "") \
    X(stcl_bank,    "0100nnnn1mmm0011", "") \
    X(ldcl_bank,    "0100nnnn1mmm0111", "") \
    X(ldc_bank,     "0100nnnn1mmm1110", "") \
    X(shad,         "0100nnnnmmmm1100", "") \
    X(shld,         "0100nnnnmmmm1101", "") \
    X(mac_w,        "0100nnnnmmmm1111", "") \
    X(movl_l_disp,  "0101nnnnmmmmdddd", "") \
    X(movb_l,       "0110nnnnmmmm0000", "") \
    X(movw_l,       "0110nnnnmmmm0001", "") \
    X(movl_l,       "0110nnnnmmmm0010", "") \
    X(mov,          "0110nnnnmmmm0011", "") \
    X(movb_l_inc,   "0110nnnnmmmm0100", "") \
    X(movw_l_inc,   "0110nnnnmmmm0101", "") \
    X(movl_l_inc,   "0110nnnnmmmm0110", "") \
    X(not,          "0110nnnnmmmm0111", "") \
    X(swap_b,       "0110nnnnmmmm1000", "") \
    X(swap_w,       "0110nnnnmmmm1001", "") \
    X(negc,         "0110nnnnmmmm1010", "") \
    X(neg,          "0110nnnnmmmm1011", "") \
    X(extu_b,       "0110nnnnmmmm1100", "") \
    X(extu_w,       "0110nnnnmmmm1101", "") \
    X(exts_b,       "0110nnnnmmmm1110", "") \
    X(exts_w,       "0110nnnnmmmm1111", "") \
    X(add_imm,      "0111nnnniiiiiiii", "") \
    X(movb_s_disp,  "10000000nnnndddd", "") \
    X(movw_s_disp,  "10000001nnnndddd", "") \
    X(movb_l_disp,  "10000100mmmmdddd", "") \
    X(movw_l_disp,  "10000101mmmmdddd", "") \
    X(cmp_eq_imm,   "10001000iiiiiiii", "") \
    X(bt,           "10001001dddddddd", "BX") \
    X(bf,           "10001011dddddddd", "BX") \
    X(bt_s,         "10001101dddddddd", "DBX") \
    X(bf_s,         "10001111dddddddd", "DBX") \
    X(movw_pc,      "1001nnnndddddddd", "") \
    X(bra,          "1010dddddddddddd", "DBX") \
    X(bsr,          "1011dddddddddddd", "DCX") \
    X(movb_s_gbr,   "11000000dddddddd", "") \
    X(movw_s_gbr,   "11000001dddddddd", "") \
    X(movl_s_gbr,   "11000010dddddddd", "") \
    X(trapa,        "11000011iiiiiiii", "X") \
    X(movb_l_gbr,   "11000100dddddddd", "") \
    X(movw_l_gbr,   "11000101dddddddd", "") \
    X(movl_l_gbr,   "11000110dddddddd", "") \
    X(mova,         "11000111dddddddd", "X") \
    X(tst_imm,      "11001000iiiiiiii", "") \
    X(and_imm,      "11001001iiiiiiii", "") \
    X(xor_imm,      "11001010iiiiiiii", "") \
    X(or_imm,       "11001011iiiiiiii", "") \
    X(tstb_gbr,     "11001100iiiiiiii", "") \
    X(andb_gbr,     "11001101iiiiiiii", "") \
    X(xorb_gbr,     "11001110iiiiiiii", "") \
    X(orb_gbr,      "11001111iiiiiiii", "") \
    X(movl_pc,      "1101nnnndddddddd", "") \
    X(mov_imm,      "1110nnnniiiiiiii", "") \
    X(fadd,         "1111nnnnmmmm0000", "") \
    X(fsub,         "1111nnnnmmmm0001", "") \
    X(fmul,         "1111nnnnmmmm0010", "") \
    X(fdiv,         "1111nnnnmmmm0011", "") \
    X(fcmp_eq,      "1111nnnnmmmm0100", "") \
    X(fcmp_gt,      "1111nnnnmmmm0101", "") \
    X(fmov_l_r0,    "1111nnnnmmmm0110", "") \
    X(fmov_s_r0,    "1111nnnnmmmm0111", "") \
    X(fmov_l,       "1111nnnnmmmm1000", "") \
    X(fmov_l_inc,   "1111nnnnmmmm1001", "") \
    X(fmov_s,       "1111nnnnmmmm1010", "") \
    X(fmov_s_dec,   "1111nnnnmmmm1011", "") \
    X(fmov,         "1111nnnnmmmm1100", "") \
    X(fmac,         "1111nnnnmmmm1110", "") \
    X(fsts,         "1111nnnn00001101", "") \
    X(flds,         "1111mmmm00011101", "") \
    X(float,        "1111nnnn00101101", "") \
    X(ftrc,         "1111mmmm00111101", "") \
    X(fneg,         "1111nnnn01001101", "") \
    X(fabs,         "1111nnnn01011101", "") \
    X(fsqrt,        "1111nnnn01101101", "") \
    X(fsrra,        "1111nnnn01111101", "") \
    X(fldi0,        "1111nnnn10001101", "") \
    X(fldi1,        "1111nnnn10011101", "") \
    X(fcnvsd,       "1111nnnn10101101", "") \
    X(fcnvds,       "1111mmmm10111101", "") \
    X(fipr,         "1111nnmm11101101", "") \
    X(ftrv,         "1111nn0111111101", "") \
    X(fsca,         "1111nnn011111101", "")

enum {
    OP_ILLEGAL = 0,
#define X(nm, pat, fl) OP_##nm,
    SH4_OPS(X)
#undef X
    OP_COUNT
};

static const struct { const char *name, *pat, *flags; } g_pat[OP_COUNT] = {
    {NULL, NULL, NULL},
#define X(nm, pat, fl) {#nm, pat, fl},
    SH4_OPS(X)
#undef X
};

typedef struct {
    uint8_t op;       /* OP_* */
    uint8_t n, m;
    uint8_t delayed;  /* 'D' flag: has a delay slot (illegal in a slot) */
    uint16_t imm;     /* raw immediate / displacement bits */
} sh4_dec;

static sh4_dec g_dec[65536];
static int g_dec_ready;

static uint32_t field(uint32_t op, const char *pat, char ch) {
    uint32_t v = 0;
    for (int i = 0; i < 16; i++)
        if (pat[i] == ch) v = (v << 1) | ((op >> (15 - i)) & 1u);
    return v;
}

static void build_decoder(void) {
    int order[OP_COUNT], nord = 0, bits[OP_COUNT];
    uint32_t mask[OP_COUNT], val[OP_COUNT];
    for (int k = 1; k < OP_COUNT; k++) {
        const char *p = g_pat[k].pat;
        mask[k] = val[k] = 0;
        bits[k] = 0;
        for (int i = 0; i < 16; i++) {
            if (p[i] == '0' || p[i] == '1') {
                mask[k] |= 1u << (15 - i);
                val[k] |= (uint32_t)(p[i] - '0') << (15 - i);
                bits[k]++;
            }
        }
        /* stable insertion by descending fixed-bit count (Python's sort) */
        int j = nord++;
        while (j > 0 && bits[order[j - 1]] < bits[k]) { order[j] = order[j - 1]; j--; }
        order[j] = k;
    }
    for (uint32_t op = 0; op < 65536; op++) {
        sh4_dec d = {0, 0, 0, 0, 0};
        for (int j = 0; j < nord; j++) {
            int k = order[j];
            if ((op & mask[k]) != val[k]) continue;
            const char *p = g_pat[k].pat;
            d.op = (uint8_t)k;
            d.n = (uint8_t)field(op, p, 'n');
            d.m = (uint8_t)field(op, p, 'm');
            d.imm = (uint16_t)(strchr(p, 'd') ? field(op, p, 'd') : field(op, p, 'i'));
            d.delayed = strchr(g_pat[k].flags, 'D') != NULL;
            break;
        }
        g_dec[op] = d;
    }
    g_dec_ready = 1;
}

double sh4_interp_init(void) {
    if (g_dec_ready) return 0.0;
    clock_t t = clock();
    build_decoder();
    return (double)(clock() - t) * 1000.0 / CLOCKS_PER_SEC;
}

const char *sh4_interp_decode(uint32_t op, int *n, int *m, int *imm) {
    if (!g_dec_ready) build_decoder();
    const sh4_dec *d = &g_dec[op & 0xFFFFu];
    if (n) *n = d->n;
    if (m) *m = d->m;
    if (imm) *imm = d->imm;
    return d->op ? g_pat[d->op].name : NULL;
}

/* ---- statistics ---- */
static uint64_t g_entries, g_calls, g_insns;

void sh4_interp_stats(uint64_t *entries, uint64_t *calls, uint64_t *insns) {
    if (entries) *entries = g_entries;
    if (calls) *calls = g_calls;
    if (insns) *insns = g_insns;
}

/* ---- execution ---- */
#define RN c->r[d->n]
#define RM c->r[d->m]
#define R0 c->r[0]
#define FRN c->fr[d->n].f
#define FRM c->fr[d->m].f
#define FUN c->fr[d->n].u
#define FUM c->fr[d->m].u
#define S8(x) ((uint32_t)(int32_t)(int8_t)(x))
#define DRN (d->n & 14)
#define DRM (d->m & 14)

int sh4_interp_can_run(uint32_t a) {
    uint32_t top = a & 0xFF000000u;
    if (top != 0x0C000000u && top != 0x8C000000u && top != 0xAC000000u) return 0;
    return (a & 0x00FFFFFFu) >= 0x00010000u;
}

/* One non-control-flow instruction (emit.py emit_op).  pc is the address of
 * the instruction itself (for a delay slot: the slot's address, as emit.py
 * uses).  Returns nonzero if execution of the function must stop. */
static int exec_op(sh4_ctx *c, const sh4_dec *d, uint32_t pc) {
    const uint32_t imm = d->imm;
    switch (d->op) {
    case OP_movl_pc: RN = RD32((pc & ~3u) + 4u + imm * 4u); break;
    case OP_movw_pc: RN = RD16S(pc + 4u + imm * 2u); break;
    case OP_mova: R0 = (pc & ~3u) + 4u + imm * 4u; break;
    case OP_mov_imm: RN = S8(imm); break;

    case OP_nop: case OP_ldtlb: case OP_ocbi: case OP_ocbp: case OP_ocbwb: break;
    case OP_clrt: c->t = 0; break;
    case OP_sett: c->t = 1; break;
    case OP_clrs: c->s = 0; break;
    case OP_sets: c->s = 1; break;
    case OP_clrmac: c->mach = c->macl = 0; break;
    case OP_div0u: c->m = c->q = c->t = 0; break;
    case OP_mov: RN = RM; break;
    case OP_add: RN += RM; break;
    case OP_sub: RN -= RM; break;
    case OP_and: RN &= RM; break;
    case OP_or: RN |= RM; break;
    case OP_xor: RN ^= RM; break;
    case OP_not: RN = ~RM; break;
    case OP_neg: RN = 0u - RM; break;
    case OP_add_imm: RN += S8(imm); break;
    case OP_and_imm: R0 &= imm; break;
    case OP_or_imm: R0 |= imm; break;
    case OP_xor_imm: R0 ^= imm; break;
    case OP_tst: c->t = (RN & RM) == 0; break;
    case OP_tst_imm: c->t = (R0 & imm) == 0; break;
    case OP_cmp_eq: c->t = RN == RM; break;
    case OP_cmp_hs: c->t = RN >= RM; break;
    case OP_cmp_hi: c->t = RN > RM; break;
    case OP_cmp_ge: c->t = (int32_t)RN >= (int32_t)RM; break;
    case OP_cmp_gt: c->t = (int32_t)RN > (int32_t)RM; break;
    case OP_cmp_pz: c->t = (int32_t)RN >= 0; break;
    case OP_cmp_pl: c->t = (int32_t)RN > 0; break;
    case OP_cmp_eq_imm: c->t = R0 == S8(imm); break;
    case OP_cmp_str: {
        uint32_t x = RN ^ RM;
        c->t = !(x & 0xFF) || !(x & 0xFF00) || !(x & 0xFF0000) || !(x & 0xFF000000u);
        break;
    }
    case OP_div0s: c->q = RN >> 31; c->m = RM >> 31; c->t = c->q ^ c->m; break;
    case OP_div1: sh4_div1(c, d->n, d->m); break;
    case OP_mul_l: c->macl = RN * RM; break;
    case OP_mulu_w: c->macl = (uint32_t)(uint16_t)RN * (uint16_t)RM; break;
    case OP_muls_w: c->macl = (uint32_t)((int32_t)(int16_t)RN * (int16_t)RM); break;
    case OP_dmulu_l: {
        uint64_t p = (uint64_t)RN * RM;
        c->mach = (uint32_t)(p >> 32); c->macl = (uint32_t)p;
        break;
    }
    case OP_dmuls_l: {
        int64_t p = (int64_t)(int32_t)RN * (int32_t)RM;
        c->mach = (uint32_t)((uint64_t)p >> 32); c->macl = (uint32_t)p;
        break;
    }
    case OP_mac_l: sh4_mac_l(c, d->n, d->m); break;
    case OP_mac_w: sh4_mac_w(c, d->n, d->m); break;
    case OP_addc: {
        uint64_t s = (uint64_t)RN + RM + c->t;
        RN = (uint32_t)s; c->t = (uint32_t)(s >> 32);
        break;
    }
    case OP_subc: {
        uint64_t s = (uint64_t)RN - RM - c->t;
        RN = (uint32_t)s; c->t = (uint32_t)(s >> 32) & 1;
        break;
    }
    case OP_negc: {
        uint64_t s = 0 - (uint64_t)RM - c->t;
        RN = (uint32_t)s; c->t = (uint32_t)(s >> 32) & 1;
        break;
    }
    case OP_addv: {
        int64_t s = (int64_t)(int32_t)RN + (int32_t)RM;
        RN = (uint32_t)s; c->t = s != (int32_t)s;
        break;
    }
    case OP_subv: {
        int64_t s = (int64_t)(int32_t)RN - (int32_t)RM;
        RN = (uint32_t)s; c->t = s != (int32_t)s;
        break;
    }
    case OP_dt: RN -= 1; c->t = RN == 0; break;
    case OP_extu_b: RN = RM & 0xFFu; break;
    case OP_extu_w: RN = RM & 0xFFFFu; break;
    case OP_exts_b: RN = (uint32_t)(int32_t)(int8_t)RM; break;
    case OP_exts_w: RN = (uint32_t)(int32_t)(int16_t)RM; break;
    case OP_swap_b: RN = (RM & 0xFFFF0000u) | ((RM & 0xFFu) << 8) | ((RM >> 8) & 0xFFu); break;
    case OP_swap_w: RN = (RM << 16) | (RM >> 16); break;
    case OP_xtrct: RN = (RN >> 16) | (RM << 16); break;
    case OP_movt: RN = c->t; break;
    case OP_shll: case OP_shal: c->t = RN >> 31; RN <<= 1; break;
    case OP_shlr: c->t = RN & 1; RN >>= 1; break;
    case OP_shar: c->t = RN & 1; RN = (uint32_t)((int32_t)RN >> 1); break;
    case OP_rotl: c->t = RN >> 31; RN = (RN << 1) | c->t; break;
    case OP_rotr: c->t = RN & 1; RN = (RN >> 1) | (c->t << 31); break;
    case OP_rotcl: { uint32_t t = RN >> 31; RN = (RN << 1) | c->t; c->t = t; break; }
    case OP_rotcr: { uint32_t t = RN & 1; RN = (RN >> 1) | (c->t << 31); c->t = t; break; }
    case OP_shll2: RN <<= 2; break;
    case OP_shll8: RN <<= 8; break;
    case OP_shll16: RN <<= 16; break;
    case OP_shlr2: RN >>= 2; break;
    case OP_shlr8: RN >>= 8; break;
    case OP_shlr16: RN >>= 16; break;
    case OP_shad: RN = sh4_shad(RN, RM); break;
    case OP_shld: RN = sh4_shld(RN, RM); break;

    /* loads */
    case OP_movb_l: RN = RD8S(RM); break;
    case OP_movw_l: RN = RD16S(RM); break;
    case OP_movl_l: RN = RD32(RM); break;
    case OP_movb_l_inc: { uint32_t v = RD8S(RM); RM += 1; RN = v; break; }
    case OP_movw_l_inc: { uint32_t v = RD16S(RM); RM += 2; RN = v; break; }
    case OP_movl_l_inc: { uint32_t v = RD32(RM); RM += 4; RN = v; break; }
    case OP_movb_l_r0: RN = RD8S(R0 + RM); break;
    case OP_movw_l_r0: RN = RD16S(R0 + RM); break;
    case OP_movl_l_r0: RN = RD32(R0 + RM); break;
    case OP_movl_l_disp: RN = RD32(RM + imm * 4u); break;
    case OP_movb_l_disp: R0 = RD8S(RM + imm); break;
    case OP_movw_l_disp: R0 = RD16S(RM + imm * 2u); break;
    case OP_movb_l_gbr: R0 = RD8S(c->gbr + imm); break;
    case OP_movw_l_gbr: R0 = RD16S(c->gbr + imm * 2u); break;
    case OP_movl_l_gbr: R0 = RD32(c->gbr + imm * 4u); break;
    /* stores */
    case OP_movb_s: WR8(RN, RM); break;
    case OP_movw_s: WR16(RN, RM); break;
    case OP_movl_s: WR32(RN, RM); break;
    case OP_movb_s_dec: { uint32_t v = RM; RN -= 1; WR8(RN, v); break; }
    case OP_movw_s_dec: { uint32_t v = RM; RN -= 2; WR16(RN, v); break; }
    case OP_movl_s_dec: { uint32_t v = RM; RN -= 4; WR32(RN, v); break; }
    case OP_movb_s_r0: WR8(R0 + RN, RM); break;
    case OP_movw_s_r0: WR16(R0 + RN, RM); break;
    case OP_movl_s_r0: WR32(R0 + RN, RM); break;
    case OP_movl_s_disp: WR32(RN + imm * 4u, RM); break;
    case OP_movb_s_disp: WR8(RN + imm, R0); break;
    case OP_movw_s_disp: WR16(RN + imm * 2u, R0); break;
    case OP_movb_s_gbr: WR8(c->gbr + imm, R0); break;
    case OP_movw_s_gbr: WR16(c->gbr + imm * 2u, R0); break;
    case OP_movl_s_gbr: WR32(c->gbr + imm * 4u, R0); break;
    case OP_movca_l: WR32(RN, R0); break;
    case OP_tas_b: { uint32_t v = sh4_read8(c, RN); c->t = v == 0; WR8(RN, v | 0x80u); break; }
    case OP_tstb_gbr: c->t = (sh4_read8(c, c->gbr + R0) & imm) == 0; break;
    case OP_andb_gbr: { uint32_t a = c->gbr + R0; WR8(a, sh4_read8(c, a) & imm); break; }
    case OP_orb_gbr: { uint32_t a = c->gbr + R0; WR8(a, sh4_read8(c, a) | imm); break; }
    case OP_xorb_gbr: { uint32_t a = c->gbr + R0; WR8(a, sh4_read8(c, a) ^ imm); break; }
    case OP_pref: sh4_pref(c, RN); break;

    /* system registers */
    case OP_sts_mach: RN = c->mach; break;
    case OP_sts_macl: RN = c->macl; break;
    case OP_sts_pr: RN = c->pr; break;
    case OP_sts_fpul: RN = c->fpul; break;
    case OP_sts_fpscr: RN = c->fpscr; break;
    case OP_lds_mach: c->mach = RN; break;
    case OP_lds_macl: c->macl = RN; break;
    case OP_lds_pr: c->pr = RN; break;
    case OP_lds_fpul: c->fpul = RN; break;
    case OP_lds_fpscr: sh4_set_fpscr(c, RN); break;
    case OP_stc_sr: RN = sh4_get_sr(c); break;
    case OP_stc_gbr: RN = c->gbr; break;
    case OP_stc_vbr: RN = c->vbr; break;
    case OP_stc_ssr: RN = c->ssr; break;
    case OP_stc_spc: RN = c->spc; break;
    case OP_stc_sgr: RN = c->sgr; break;
    case OP_stc_dbr: RN = c->dbr; break;
    case OP_stc_bank: RN = c->rbank[d->m]; break;
    case OP_ldc_sr: sh4_set_sr(c, RN); break;
    case OP_ldc_gbr: c->gbr = RN; break;
    case OP_ldc_vbr: c->vbr = RN; break;
    case OP_ldc_ssr: c->ssr = RN; break;
    case OP_ldc_spc: c->spc = RN; break;
    case OP_ldc_dbr: c->dbr = RN; break;
    case OP_ldc_bank: c->rbank[d->m] = RN; break;

    /* stc.l / sts.l: pre-decrement store */
#define STL(src) { uint32_t v = (src); RN -= 4; WR32(RN, v); break; }
    case OP_stsl_mach: STL(c->mach)
    case OP_stsl_macl: STL(c->macl)
    case OP_stsl_pr: STL(c->pr)
    case OP_stsl_fpul: STL(c->fpul)
    case OP_stsl_fpscr: STL(c->fpscr)
    case OP_stcl_gbr: STL(c->gbr)
    case OP_stcl_vbr: STL(c->vbr)
    case OP_stcl_ssr: STL(c->ssr)
    case OP_stcl_spc: STL(c->spc)
    case OP_stcl_sgr: STL(c->sgr)
    case OP_stcl_dbr: STL(c->dbr)
    case OP_stcl_sr: STL(sh4_get_sr(c))
    case OP_stcl_bank: STL(c->rbank[d->m])
#undef STL
    /* ldc.l / lds.l: post-increment load */
#define LDL(stmt) { uint32_t v = RD32(RN); RN += 4; stmt; break; }
    case OP_ldsl_mach: LDL(c->mach = v)
    case OP_ldsl_macl: LDL(c->macl = v)
    case OP_ldsl_pr: LDL(c->pr = v)
    case OP_ldsl_fpul: LDL(c->fpul = v)
    case OP_ldsl_fpscr: LDL(sh4_set_fpscr(c, v))
    case OP_ldcl_gbr: LDL(c->gbr = v)
    case OP_ldcl_vbr: LDL(c->vbr = v)
    case OP_ldcl_ssr: LDL(c->ssr = v)
    case OP_ldcl_spc: LDL(c->spc = v)
    case OP_ldcl_dbr: LDL(c->dbr = v)
    case OP_ldcl_sr: LDL(sh4_set_sr(c, v))
    case OP_ldcl_bank: LDL(c->rbank[d->m] = v)
#undef LDL

    case OP_trapa: sh4_trapa(c, imm, pc); break;
    case OP_sleep: sh4_sleep(c, pc); break;

    /* FPU, mode independent */
    case OP_fsts: FUN = c->fpul; break;
    case OP_flds: c->fpul = FUM; break;
    case OP_fneg: FUN ^= 0x80000000u; break;
    case OP_fabs: FUN &= 0x7FFFFFFFu; break;
    case OP_fldi0: FUN = 0x00000000u; break;
    case OP_fldi1: FUN = 0x3F800000u; break;
    case OP_fsrra: FUN = sh4_fsrra(c, FUN); break;
    case OP_fipr: sh4_fipr(c, d->n * 4, d->m * 4); break;
    case OP_ftrv: sh4_ftrv(c, d->n * 4); break;
    case OP_fsca: sh4_fsca(c, d->n * 2); break;
    case OP_frchg: sh4_frchg(c); break;
    case OP_fschg: c->fpscr ^= FPSCR_SZ; break;
    case OP_fmac: FRN = sh4_fmac(c, c->fr[0].f, FRM, FRN); break;

    /* FPU, PR dependent */
#define FBIN(o) \
    if (c->fpscr & FPSCR_PR) sh4_set_dr(c, DRN, sh4_get_dr(c, DRN) o sh4_get_dr(c, DRM)); \
    else FRN = FRN o FRM; \
    break;
    case OP_fadd: FBIN(+)
    case OP_fsub: FBIN(-)
#undef FBIN
#define FBINF(o, fn) \
    if (c->fpscr & FPSCR_PR) sh4_set_dr(c, DRN, sh4_get_dr(c, DRN) o sh4_get_dr(c, DRM)); \
    else FRN = fn(c, FRN, FRM); \
    break;
    case OP_fmul: FBINF(*, sh4_fmul)
    case OP_fdiv: FBINF(/, sh4_fdiv)
#undef FBINF
    case OP_fcmp_eq:
        if (c->fpscr & FPSCR_PR) c->t = sh4_get_dr(c, DRN) == sh4_get_dr(c, DRM);
        else c->t = FRN == FRM;
        break;
    case OP_fcmp_gt:
        if (c->fpscr & FPSCR_PR) c->t = sh4_get_dr(c, DRN) > sh4_get_dr(c, DRM);
        else c->t = FRN > FRM;
        break;
    case OP_fsqrt:
        if (c->fpscr & FPSCR_PR) sh4_set_dr(c, DRN, sh4_sqrtd(sh4_get_dr(c, DRN)));
        else FRN = sh4_sqrtf(FRN);
        break;
    case OP_float:
        if (c->fpscr & FPSCR_PR) sh4_set_dr(c, DRN, (double)(int32_t)c->fpul);
        else FRN = (float)(int32_t)c->fpul;
        break;
    case OP_ftrc:
        if (c->fpscr & FPSCR_PR) c->fpul = sh4_ftrc_d(sh4_get_dr(c, DRM));
        else c->fpul = sh4_ftrc(FRM);
        break;
    case OP_fcnvsd: { sh4_freg x; x.u = c->fpul; sh4_set_dr(c, DRN, (double)x.f); break; }
    case OP_fcnvds: { sh4_freg x; x.f = (float)sh4_get_dr(c, DRM); c->fpul = x.u; break; }

    /* FPU moves, SZ dependent */
    case OP_fmov:
        if (c->fpscr & FPSCR_SZ) {
            sh4_freg *dd = FPAIR(c, d->n), *s = FPAIR(c, d->m);
            dd[0] = s[0]; dd[1] = s[1];
        } else {
            FUN = FUM;
        }
        break;
    case OP_fmov_l: case OP_fmov_l_inc: case OP_fmov_l_r0: {
        uint32_t a = d->op == OP_fmov_l_r0 ? R0 + RM : RM;
        if (c->fpscr & FPSCR_SZ) {
            sh4_freg *dd = FPAIR(c, d->n);
            dd[0].u = RD32(a); dd[1].u = RD32(a + 4);
            if (d->op == OP_fmov_l_inc) RM += 8;
        } else {
            FUN = RD32(a);
            if (d->op == OP_fmov_l_inc) RM += 4;
        }
        break;
    }
    case OP_fmov_s: case OP_fmov_s_dec: case OP_fmov_s_r0:
        if (c->fpscr & FPSCR_SZ) {
            sh4_freg *s = FPAIR(c, d->m);
            if (d->op == OP_fmov_s_dec) RN -= 8;
            uint32_t a = d->op == OP_fmov_s_r0 ? R0 + RN : RN;
            WR32(a, s[0].u); WR32(a + 4, s[1].u);
        } else {
            if (d->op == OP_fmov_s_dec) RN -= 4;
            uint32_t a = d->op == OP_fmov_s_r0 ? R0 + RN : RN;
            WR32(a, FUM);
        }
        break;

    default:   /* OP_ILLEGAL (control flow never gets here) */
        sh4_illegal(c, pc);
        return 1;
    }
    return 0;
}

/* Delay slot of the branch at pc (emit.py slot_code). */
static int exec_slot(sh4_ctx *c, uint32_t pc) {
    const sh4_dec *d = &g_dec[sh4_read16(c, pc + 2)];
    g_insns++;
    if (d->op == OP_ILLEGAL || d->delayed) {
        sh4_illegal(c, pc + 2);
        return 1;
    }
    return exec_op(c, d, pc + 2);
}

/* Calls: like generated code, a translated target is called directly,
 * anything else goes through sh4_call (interpreter fallback / BIOS HLE). */
static void do_call(sh4_ctx *c, uint32_t tgt) {
    sh4_func f = sh4_lookup(tgt);
    if (f) f(c);
    else sh4_call(c, tgt);
}

void sh4_interp_run(sh4_ctx *c, uint32_t pc) {
    if (!g_dec_ready) build_decoder();
    g_calls++;
    SH4_POLL(c);
    for (;;) {
        if (!SH4_IS_RAM(pc)) {
            sh4_bad_jump(c, pc, pc);
            return;
        }
        const sh4_dec *d = &g_dec[sh4_read16(c, pc)];
        g_insns++;
        uint32_t tgt;
        switch (d->op) {
        case OP_bt: case OP_bf:
            SH4_TICK(c, 1);
            if ((d->op == OP_bt) == (c->t != 0)) {
                tgt = pc + 4u + (uint32_t)(int32_t)(int8_t)d->imm * 2u;
                goto branch;
            }
            pc += 2;
            continue;
        case OP_bt_s: case OP_bf_s: {
            uint32_t cond = c->t;
            SH4_TICK(c, 2);
            if (exec_slot(c, pc)) return;
            if ((d->op == OP_bt_s) == (cond != 0)) {
                tgt = pc + 4u + (uint32_t)(int32_t)(int8_t)d->imm * 2u;
                goto branch;
            }
            pc += 4;
            continue;
        }
        case OP_bra:
            SH4_TICK(c, 2);
            if (exec_slot(c, pc)) return;
            tgt = pc + 4u + (uint32_t)((int32_t)((uint32_t)d->imm << 20) >> 20) * 2u;
            goto branch;
        case OP_bsr: case OP_bsrf: case OP_jsr:
            SH4_TICK(c, 2);
            if (d->op == OP_bsr) tgt = pc + 4u + (uint32_t)((int32_t)((uint32_t)d->imm << 20) >> 20) * 2u;
            else if (d->op == OP_bsrf) tgt = pc + 4u + RN;
            else tgt = RN;
            c->pr = pc + 4u;
            if (exec_slot(c, pc)) return;
            do_call(c, tgt);
            pc += 4;
            continue;
        case OP_jmp: case OP_braf: {
            SH4_TICK(c, 2);
            tgt = d->op == OP_jmp ? RN : pc + 4u + RN;
            if (exec_slot(c, pc)) return;
            sh4_func f = sh4_lookup(tgt);
            if (f) { f(c); return; }
            if (!sh4_interp_can_run(tgt)) { sh4_call(c, tgt); return; }
            goto branch;
        }
        case OP_rts:
            SH4_TICK(c, 2);
            exec_slot(c, pc);
            return;
        case OP_rte:
            SH4_TICK(c, 2);
            if (exec_slot(c, pc)) return;
            sh4_rte(c, pc);
            return;
        default:
            SH4_TICK(c, 1);
            if (exec_op(c, d, pc)) return;
            pc += 2;
            continue;
        }
    branch:
        if (tgt <= pc) SH4_POLL(c);   /* backward branch: loop header */
        pc = tgt;
    }
}

/* ---- fallback entry from sh4_call, with entry-point logging ---- */
static int g_enabled = -1;

int sh4_interp_enabled(void) {
    if (g_enabled < 0) {
        const char *e = getenv("ILLBLEED_INTERP");
        g_enabled = !(e && e[0] == '0');
    }
    return g_enabled;
}

#define SEEN_SIZE 4096u   /* open addressing; entry points are few */
typedef struct { uint32_t a[SEEN_SIZE]; unsigned n; } addr_set;
static addr_set g_run_seen;    /* reported on stderr this run */
static addr_set g_file_seen;   /* present in the log file */
static FILE *g_log;
static int g_log_opened;
static const char *g_log_path;

/* returns 1 if newly inserted (0 if present, or if the set is full) */
static int seen_insert(addr_set *s, uint32_t a) {
    if (s->n >= SEEN_SIZE / 2) return 0;
    for (uint32_t h = (a * 2654435761u) >> 20;; h++) {
        h &= SEEN_SIZE - 1;
        if (s->a[h] == a) return 0;
        if (s->a[h] == 0) { s->a[h] = a; s->n++; return 1; }
    }
}

static void open_log(void) {
    g_log_opened = 1;
    g_log_path = getenv("ILLBLEED_INTERP_LOG");
    if (!g_log_path || !*g_log_path) g_log_path = "interp_entries.txt";
    /* entries already in the file (earlier runs) are not appended again */
    FILE *in = fopen(g_log_path, "r");
    if (in) {
        char line[256];
        while (fgets(line, sizeof line, in)) {
            char *end;
            unsigned long v = strtoul(line, &end, 16);
            if (end != line && v) seen_insert(&g_file_seen, 0x8C000000u | ((uint32_t)v & 0x00FFFFFFu));
        }
        fclose(in);
    }
    g_log = fopen(g_log_path, "a");
    if (!g_log) fprintf(stderr, "[interp] cannot open %s for appending\n", g_log_path);
}

static int g_last_canon_valid;
static uint32_t g_last_canon;

/* once a session, at the exit: the total (the per-entry lines are easy to
 * miss in a long log; tests fail on any, tools/golden.py) */
static void summary_at_exit(void) {
    fprintf(stderr, "[interp] this session: %llu untranslated entry point(s) interpreted, %llu call(s) "
            "(listed in %s; add them to the game's extra_functions.txt)\n",
            (unsigned long long)g_entries, (unsigned long long)g_calls, g_log_path ? g_log_path : "interp_entries.txt");
}

const char *sh4_interp_log_path(void) { return g_log_opened ? g_log_path : NULL; }

static void note_entry(sh4_ctx *c, uint32_t target, uint32_t canon) {
    if (g_last_canon_valid && g_last_canon == canon) return;   /* hot repeat */
    if (!g_log_opened) { open_log(); atexit(summary_at_exit); }
    g_last_canon = canon;
    g_last_canon_valid = 1;
    if (!seen_insert(&g_run_seen, canon)) return;
    g_entries++;
    fprintf(stderr,
            "[interp] no translated function at 0x%08X (pr=0x%08X): interpreting it; "
            "add 0x%08X to config/extra_functions.txt (logged to %s)\n",
            target, c->pr, canon, g_log_path);
    if (g_log && seen_insert(&g_file_seen, canon)) {
        fprintf(g_log, "0x%08X  # interpreted at run time, first called with pr=0x%08X\n",
                canon, c->pr);
        fflush(g_log);
    }
}

int sh4_interp_fallback(sh4_ctx *c, uint32_t target) {
    if (!sh4_interp_enabled() || !sh4_interp_can_run(target)) return 0;
    if (!g_dec_ready) build_decoder();
    if (g_dec[sh4_read16(c, target)].op == OP_ILLEGAL) return 0;
    note_entry(c, target, 0x8C000000u | (target & 0x00FFFFFFu));
    sh4_interp_run(c, target);
    return 1;
}
