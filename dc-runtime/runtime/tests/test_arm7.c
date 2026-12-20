/* ARM7 interpreter tests (runtime/src/arm7.c): data processing and flags,
 * shifter operands, single/halfword/block transfers, branches, multiplies,
 * mode switches with banked registers, SWI, FIQ entry and return, and the
 * bus split between the RAM fast path and the register callbacks. */
#include "arm7.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail, g_checks;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; \
    fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); \
    fprintf(stderr, "\n"); } } while (0)
#define CHECK_EQ(a, b) do { uint32_t a_ = (uint32_t)(a), b_ = (uint32_t)(b); \
    CHECK(a_ == b_, "%s = 0x%08X, expected 0x%08X", #a, a_, b_); } while (0)

#define RAM_SIZE 0x10000u
static uint8_t ram[RAM_SIZE];
static arm7 cpu;
static uint32_t io_last_addr, io_last_val, io_writes;
static uint32_t io_read_val = 0x1234ABCDu;

static uint32_t io_r32(void *u, uint32_t a) { (void)u; io_last_addr = a; return io_read_val; }
static uint16_t io_r16(void *u, uint32_t a) { (void)u; io_last_addr = a; return (uint16_t)io_read_val; }
static uint8_t io_r8(void *u, uint32_t a) { (void)u; io_last_addr = a; return (uint8_t)io_read_val; }
static void io_w32(void *u, uint32_t a, uint32_t v) { (void)u; io_last_addr = a; io_last_val = v; io_writes++; }
static void io_w16(void *u, uint32_t a, uint16_t v) { (void)u; io_last_addr = a; io_last_val = v; io_writes++; }
static void io_w8(void *u, uint32_t a, uint8_t v) { (void)u; io_last_addr = a; io_last_val = v; io_writes++; }

/* ---- encoders (cond = AL unless noted) ---- */
enum { AND, EOR, SUB, RSB, ADD, ADC, SBC, RSC, TST, TEQ, CMP, CMN, ORR, MOV, BIC, MVN };
enum { LSL, LSR, ASR, ROR };
#define AL 0xE0000000u
static uint32_t dpi(int op, int s, int rn, int rd, int rot, uint32_t imm) {
    return AL | 1u << 25 | (uint32_t)op << 21 | (uint32_t)s << 20 | (uint32_t)rn << 16 | (uint32_t)rd << 12 |
           (uint32_t)rot << 8 | imm;
}
static uint32_t dpr(int op, int s, int rn, int rd, int sh, int type, int rm) {
    return AL | (uint32_t)op << 21 | (uint32_t)s << 20 | (uint32_t)rn << 16 | (uint32_t)rd << 12 |
           (uint32_t)sh << 7 | (uint32_t)type << 5 | (uint32_t)rm;
}
static uint32_t dprs(int op, int s, int rn, int rd, int rs, int type, int rm) {
    return AL | (uint32_t)op << 21 | (uint32_t)s << 20 | (uint32_t)rn << 16 | (uint32_t)rd << 12 |
           (uint32_t)rs << 8 | (uint32_t)type << 5 | 1u << 4 | (uint32_t)rm;
}
static uint32_t ldst(int p, int u, int b, int w, int l, int rn, int rd, uint32_t imm) {
    return AL | 1u << 26 | (uint32_t)p << 24 | (uint32_t)u << 23 | (uint32_t)b << 22 | (uint32_t)w << 21 |
           (uint32_t)l << 20 | (uint32_t)rn << 16 | (uint32_t)rd << 12 | imm;
}
/* register offset: rm shifted by sh of type */
static uint32_t ldstr(int p, int u, int b, int w, int l, int rn, int rd, int sh, int type, int rm) {
    return AL | 3u << 25 | (uint32_t)p << 24 | (uint32_t)u << 23 | (uint32_t)b << 22 | (uint32_t)w << 21 |
           (uint32_t)l << 20 | (uint32_t)rn << 16 | (uint32_t)rd << 12 | (uint32_t)sh << 7 | (uint32_t)type << 5 |
           (uint32_t)rm;
}
/* halfword/signed: sh 1 = H, 2 = SB, 3 = SH; immediate offset */
static uint32_t ldsth(int p, int u, int w, int l, int rn, int rd, int sh, uint32_t imm) {
    return AL | 0x90u | (uint32_t)p << 24 | (uint32_t)u << 23 | 1u << 22 | (uint32_t)w << 21 | (uint32_t)l << 20 |
           (uint32_t)rn << 16 | (uint32_t)rd << 12 | ((imm >> 4) & 15) << 8 | (uint32_t)sh << 5 | (imm & 15);
}
static uint32_t ldm(int p, int u, int s, int w, int l, int rn, uint32_t list) {
    return AL | 4u << 25 | (uint32_t)p << 24 | (uint32_t)u << 23 | (uint32_t)s << 22 | (uint32_t)w << 21 |
           (uint32_t)l << 20 | (uint32_t)rn << 16 | list;
}
static uint32_t branch(uint32_t from, uint32_t to, int link, uint32_t cond) {
    return cond | 0x0A000000u | (link ? 1u << 24 : 0) | (((to - from - 8) >> 2) & 0xFFFFFFu);
}
static uint32_t mul(int acc, int s, int rd, int rn, int rs, int rm) {
    return AL | 0x90u | (uint32_t)acc << 21 | (uint32_t)s << 20 | (uint32_t)rd << 16 | (uint32_t)rn << 12 |
           (uint32_t)rs << 8 | (uint32_t)rm;
}
static uint32_t mull(int sign, int acc, int s, int hi, int lo, int rs, int rm) {
    return AL | 0x00800090u | (uint32_t)sign << 22 | (uint32_t)acc << 21 | (uint32_t)s << 20 | (uint32_t)hi << 16 |
           (uint32_t)lo << 12 | (uint32_t)rs << 8 | (uint32_t)rm;
}
#define MSR_CPSR_C_IMM(imm) (AL | 0x0321F000u | (imm))
#define MSR_CPSR_F_IMM(rot, imm) (AL | 0x0328F000u | (uint32_t)(rot) << 8 | (imm))
#define MRS_CPSR(rd) (AL | 0x010F0000u | (uint32_t)(rd) << 12)
#define MRS_SPSR(rd) (AL | 0x014F0000u | (uint32_t)(rd) << 12)

static void w32(uint32_t a, uint32_t v) { memcpy(ram + a, &v, 4); }
static uint32_t r32(uint32_t a) { uint32_t v; memcpy(&v, ram + a, 4); return v; }

/* load a program at 0x1000, reset to `mode` with given flags, run n steps */
static void load(const uint32_t *prog, int n) {
    for (int i = 0; i < n; i++) w32(0x1000 + 4 * (uint32_t)i, prog[i]);
}
static void start(uint32_t cpsr) {
    arm7_reset(&cpu);
    arm7_set_cpsr(&cpu, cpsr);
    cpu.r[15] = 0x1000;
}
static void steps(int n) { while (n--) arm7_step(&cpu); }

static void test_dp_flags(void) {
    uint32_t p[] = {
        dpi(MOV, 0, 0, 0, 0, 5),            /* r0 = 5 */
        dpi(CMP, 0, 0, 0, 0, 5) | 1u << 20, /* cmp r0,#5 -> Z C */
        dpi(MVN, 0, 0, 1, 0, 0),            /* r1 = 0xFFFFFFFF */
        dpi(MOV, 0, 0, 2, 1, 2),            /* r2 = 2 ror 2 = 0x80000000 */
        dpi(SUB, 1, 2, 3, 0, 1),            /* subs r3 = 0x7FFFFFFF: V, C */
        dpi(ADD, 1, 3, 4, 0, 1),            /* adds r4 = 0x80000000: N V */
        dpi(ADD, 1, 1, 5, 0, 1),            /* adds r5 = 0: Z C */
        dpi(ADC, 0, 0, 6, 0, 10),           /* adc r6 = 5 + 10 + 1 = 16 */
        dpi(SBC, 1, 0, 7, 0, 10),           /* sbcs r7 = 5 - 10 - !C(0) = -5: N, C=0 */
        dpi(RSB, 0, 0, 8, 0, 100),          /* r8 = 100 - 5 = 95 */
        dpi(RSC, 0, 0, 9, 0, 100),          /* C=0: r9 = 100 - 5 - 1 = 94 */
        dpr(EOR, 0, 0, 10, 0, LSL, 0),      /* r10 = 0 */
        dpi(ORR, 0, 10, 10, 0, 0xF0),
        dpi(BIC, 0, 10, 10, 0, 0x30),       /* 0xC0 */
        dpi(TST, 1, 10, 0, 0, 0x01),        /* Z */
        dpi(TEQ, 1, 10, 0, 0, 0xC0),        /* Z */
        dpi(CMN, 1, 1, 0, 0, 1),            /* -1 + 1: Z C */
        dpi(MOV, 1, 0, 11, 0, 0),           /* movs #0, rot 0: C unchanged (still 1) */
    };
    load(p, (int)(sizeof p / sizeof p[0]));
    start(ARM7_SVC | ARM7_I | ARM7_F);
    steps(2);
    CHECK((cpu.cpsr & (ARM7_Z | ARM7_C)) == (ARM7_Z | ARM7_C), "cmp equal: cpsr 0x%08X", cpu.cpsr);
    steps(3);
    CHECK_EQ(cpu.r[3], 0x7FFFFFFFu);
    CHECK((cpu.cpsr & 0xF0000000u) == (ARM7_C | ARM7_V), "subs overflow: cpsr 0x%08X", cpu.cpsr);
    steps(1);
    CHECK_EQ(cpu.r[4], 0x80000000u);
    CHECK((cpu.cpsr & 0xF0000000u) == (ARM7_N | ARM7_V), "adds overflow: cpsr 0x%08X", cpu.cpsr);
    steps(1);
    CHECK((cpu.cpsr & 0xF0000000u) == (ARM7_Z | ARM7_C), "adds carry-out: cpsr 0x%08X", cpu.cpsr);
    steps(1);
    CHECK_EQ(cpu.r[6], 16);
    steps(1);
    CHECK_EQ(cpu.r[7], (uint32_t)-5);
    CHECK((cpu.cpsr & 0xF0000000u) == ARM7_N, "sbcs borrow: cpsr 0x%08X", cpu.cpsr);
    steps(2);
    CHECK_EQ(cpu.r[8], 95);
    CHECK_EQ(cpu.r[9], 94);
    steps(3);
    CHECK_EQ(cpu.r[10], 0xC0);
    steps(1);
    CHECK(cpu.cpsr & ARM7_Z, "tst");
    steps(1);
    CHECK(cpu.cpsr & ARM7_Z, "teq");
    steps(1);
    CHECK((cpu.cpsr & (ARM7_Z | ARM7_C)) == (ARM7_Z | ARM7_C), "cmn");
    steps(1);
    CHECK((cpu.cpsr & (ARM7_Z | ARM7_C)) == (ARM7_Z | ARM7_C), "movs keeps C: 0x%08X", cpu.cpsr);
}

static void test_shifter(void) {
    uint32_t p[] = {
        /* 0x1000 */ dpi(MOV, 0, 0, 0, 4, 0x81),     /* r0 = 0x81 ror 8 = 0x81000000 */
        /* 0x1004 */ dpr(MOV, 1, 0, 1, 4, LSL, 0),   /* 0x10000000, C = r0[28] = 0 */
        /* 0x1008 */ dpr(MOV, 1, 0, 2, 1, LSL, 0),   /* 0x02000000, C = 1 */
        /* 0x100C */ dpr(MOV, 1, 0, 3, 0, LSR, 0),   /* lsr #32: 0, C = 1 */
        /* 0x1010 */ dpr(MOV, 1, 0, 4, 4, ASR, 0),   /* 0xF8100000, C = 0 */
        /* 0x1014 */ dpr(MOV, 1, 0, 5, 0, ASR, 0),   /* asr #32: 0xFFFFFFFF, C = 1 */
        /* 0x1018 */ dpr(MOV, 1, 0, 6, 0, ROR, 0),   /* rrx: 0xC0800000, C = 0 */
        /* 0x101C */ dpr(MOV, 1, 0, 6, 8, ROR, 0),   /* ror #8: 0x00810000, C = 0 */
        /* 0x1020 */ dpi(MOV, 0, 0, 7, 0, 3),
        /* 0x1024 */ dprs(MOV, 0, 0, 8, 7, LSR, 0),  /* lsr by r7=3: 0x10200000 */
        /* 0x1028 */ dpi(MOV, 0, 0, 7, 0, 33),
        /* 0x102C */ dprs(MOV, 1, 0, 8, 7, LSL, 0),  /* lsl by 33: 0, C = 0 */
        /* 0x1030 */ dpi(MOV, 0, 0, 7, 0, 32),
        /* 0x1034 */ dprs(MOV, 1, 0, 9, 7, ROR, 0),  /* ror by 32: r0, C = r0[31] = 1 */
        /* 0x1038 */ dpi(MOV, 0, 0, 7, 0, 0),
        /* 0x103C */ dprs(MOV, 1, 0, 9, 7, LSR, 0),  /* lsr by 0: r0, C unchanged (1) */
        /* 0x1040 */ dpi(MOV, 1, 0, 10, 0, 0),       /* clears Z.. sets Z; C unchanged */
        /* 0x1044 */ dpi(MOV, 1, 0, 10, 1, 2),       /* #0x80000000 (rot 2): C = 1, N */
        /* 0x1048 */ dpr(MOV, 0, 0, 11, 0, LSL, 15), /* r11 = pc = 0x1048 + 8 */
        /* 0x104C */ dprs(ADD, 0, 15, 12, 7, LSL, 15), /* r12 = (pc+12) + (pc+12) << 0 */
    };
    load(p, (int)(sizeof p / sizeof p[0]));
    start(ARM7_SVC | ARM7_I | ARM7_F);
    steps(2);
    CHECK_EQ(cpu.r[1], 0x10000000u);
    CHECK(!(cpu.cpsr & ARM7_C), "lsl #4 carry");
    steps(1);
    CHECK_EQ(cpu.r[2], 0x02000000u);
    CHECK(cpu.cpsr & ARM7_C, "lsl #1 carry");
    steps(1);
    CHECK_EQ(cpu.r[3], 0);
    CHECK((cpu.cpsr & (ARM7_C | ARM7_Z)) == (ARM7_C | ARM7_Z), "lsr #32");
    steps(1);
    CHECK_EQ(cpu.r[4], 0xF8100000u);
    CHECK(!(cpu.cpsr & ARM7_C), "asr #4 carry");
    steps(1);
    CHECK_EQ(cpu.r[5], 0xFFFFFFFFu);
    CHECK(cpu.cpsr & ARM7_C, "asr #32 carry");
    steps(1);
    CHECK_EQ(cpu.r[6], 0xC0800000u);
    CHECK(!(cpu.cpsr & ARM7_C), "rrx carry");
    steps(1);
    CHECK_EQ(cpu.r[6], 0x00810000u);
    steps(2);
    CHECK_EQ(cpu.r[8], 0x10200000u);
    steps(2);
    CHECK_EQ(cpu.r[8], 0);
    CHECK(!(cpu.cpsr & ARM7_C), "lsl by 33 carry");
    steps(2);
    CHECK_EQ(cpu.r[9], 0x81000000u);
    CHECK(cpu.cpsr & ARM7_C, "ror by 32 carry");
    steps(2);
    CHECK_EQ(cpu.r[9], 0x81000000u);
    CHECK(cpu.cpsr & ARM7_C, "shift by 0 keeps carry");
    steps(1);
    CHECK(cpu.cpsr & ARM7_Z, "movs #0");
    CHECK(cpu.cpsr & ARM7_C, "movs #0 keeps carry");
    steps(1);
    CHECK_EQ(cpu.r[10], 0x80000000u);
    CHECK((cpu.cpsr & 0xE0000000u) == (ARM7_N | ARM7_C), "rotated immediate carry: 0x%08X", cpu.cpsr);
    steps(1);
    CHECK_EQ(cpu.r[11], 0x1050);
    steps(1);
    CHECK_EQ(cpu.r[12], 0x1058u * 2);
}

static void test_transfers(void) {
    w32(0x2000, 0x11223344u);
    w32(0x2004, 0x55667788u);
    w32(0x2008, 0x8899AABBu);
    uint32_t p[] = {
        dpi(MOV, 0, 0, 0, 12, 0x20),           /* r0 = 0x2000 (0x20 ror 24) */
        ldst(1, 1, 0, 0, 1, 0, 1, 4),          /* ldr r1, [r0, #4] */
        ldst(1, 1, 0, 1, 1, 0, 2, 4),          /* ldr r2, [r0, #4]! -> r0 = 0x2004 */
        ldst(0, 0, 0, 0, 1, 0, 3, 4),          /* ldr r3, [r0], #-4 -> r0 = 0x2000 */
        ldst(1, 1, 1, 0, 1, 0, 4, 2),          /* ldrb r4, [r0, #2] = 0x22 */
        ldst(1, 1, 0, 0, 1, 0, 5, 1),          /* ldr r5, [r0, #1]: rotated 0x44112233 */
        dpi(MOV, 0, 0, 6, 0, 2),
        ldstr(1, 1, 0, 0, 1, 0, 7, 2, LSL, 6), /* ldr r7, [r0, r6, lsl #2] = word at 0x2008 */
        ldst(1, 1, 0, 0, 0, 0, 7, 0x10),       /* str r7, [r0, #0x10] */
        ldst(1, 1, 1, 0, 0, 0, 1, 0x14),       /* strb r1, [r0, #0x14] */
        ldsth(1, 1, 0, 1, 0, 8, 1, 6),         /* ldrh r8, [r0, #6] = 0x5566 */
        ldsth(1, 1, 0, 1, 0, 9, 2, 0xB),       /* ldrsb r9, [r0, #0xB] = 0xFFFFFF88 */
        ldsth(1, 1, 0, 1, 0, 10, 3, 0xA),      /* ldrsh r10, [r0, #0xA] = 0xFFFF8899 */
        ldsth(1, 1, 0, 0, 0, 10, 1, 0x18),     /* strh r10, [r0, #0x18] */
        ldst(1, 1, 0, 0, 0, 0, 15, 0x1C),      /* str pc, [r0, #0x1C] -> addr + 12 */
        AL | 0x01000090u | 0u << 22 | 0u << 16 | 11u << 12 | 1u, /* swp r11, r1, [r0] */
    };
    load(p, (int)(sizeof p / sizeof p[0]));
    start(ARM7_SVC | ARM7_I | ARM7_F);
    steps(2);
    CHECK_EQ(cpu.r[0], 0x2000);
    CHECK_EQ(cpu.r[1], 0x55667788u);
    steps(1);
    CHECK_EQ(cpu.r[2], 0x55667788u);
    CHECK_EQ(cpu.r[0], 0x2004);
    steps(1);
    CHECK_EQ(cpu.r[3], 0x55667788u);
    CHECK_EQ(cpu.r[0], 0x2000);
    steps(1);
    CHECK_EQ(cpu.r[4], 0x22);
    steps(1);
    CHECK_EQ(cpu.r[5], 0x44112233u);
    steps(2);
    CHECK_EQ(cpu.r[7], 0x8899AABBu);
    steps(2);
    CHECK_EQ(r32(0x2010), 0x8899AABBu);
    CHECK_EQ(ram[0x2014], 0x88);
    steps(1);
    CHECK_EQ(cpu.r[8], 0x5566);
    steps(1);
    CHECK_EQ(cpu.r[9], 0xFFFFFF88u);
    steps(1);
    CHECK_EQ(cpu.r[10], 0xFFFF8899u);
    steps(1);
    CHECK_EQ(r32(0x2018) & 0xFFFF, 0x8899);
    steps(1);
    CHECK_EQ(r32(0x201C), 0x1038 + 12);
    steps(1);
    CHECK_EQ(cpu.r[11], 0x11223344u);
    CHECK_EQ(r32(0x2000), 0x55667788u);

    /* bus split: 0x800000+ goes to the callbacks */
    uint32_t q[] = {
        dpi(MOV, 0, 0, 0, 5, 0x02),            /* r0 = 0x2 ror 10 = 0x00800000 */
        dpi(ADD, 0, 0, 0, 0, 0xB0),            /* r0 = 0x008000B0 */
        ldst(1, 1, 0, 0, 1, 0, 1, 0),          /* ldr r1, [r0] */
        ldst(1, 1, 0, 0, 0, 0, 1, 4),          /* str r1, [r0, #4] */
        ldsth(1, 1, 0, 0, 0, 1, 1, 8),         /* strh r1, [r0, #8] */
    };
    load(q, (int)(sizeof q / sizeof q[0]));
    start(ARM7_SVC | ARM7_I | ARM7_F);
    steps(3);
    CHECK_EQ(cpu.r[0], 0x008000B0u);
    CHECK_EQ(cpu.r[1], 0x1234ABCDu);
    CHECK_EQ(io_last_addr, 0x008000B0u);
    steps(1);
    CHECK_EQ(io_last_addr, 0x008000B4u);
    CHECK_EQ(io_last_val, 0x1234ABCDu);
    steps(1);
    CHECK_EQ(io_last_addr, 0x008000B8u);
    CHECK_EQ(io_last_val, 0xABCD);
}

static void test_block(void) {
    uint32_t p[] = {
        /* 0x1000 */ dpi(MOV, 0, 0, 13, 12, 0x30),            /* sp = 0x3000 */
        /* 0x1004 */ dpi(MOV, 0, 0, 0, 0, 1),
        /* 0x1008 */ dpi(MOV, 0, 0, 1, 0, 2),
        /* 0x100C */ dpi(MOV, 0, 0, 2, 0, 3),
        /* 0x1010 */ dpi(MOV, 0, 0, 14, 0, 0x40),
        /* 0x1014 */ dpi(ORR, 0, 14, 14, 12, 0x10),           /* lr = 0x1040 */
        /* 0x1018 */ ldm(1, 0, 0, 1, 0, 13, 0x4007),          /* stmdb sp!, {r0-r2, lr} */
        /* 0x101C */ ldm(0, 1, 0, 1, 1, 13, 0x8070),          /* ldmia sp!, {r4-r6, pc} */
    };
    load(p, (int)(sizeof p / sizeof p[0]));
    w32(0x1040, dpi(MOV, 0, 0, 7, 0, 7));
    start(ARM7_SVC | ARM7_I | ARM7_F);
    steps(7);
    CHECK_EQ(cpu.r[13], 0x3000 - 16);
    CHECK_EQ(r32(0x3000 - 16), 1);
    CHECK_EQ(r32(0x3000 - 12), 2);
    CHECK_EQ(r32(0x3000 - 8), 3);
    CHECK_EQ(r32(0x3000 - 4), 0x1040);
    steps(1);
    CHECK_EQ(cpu.r[13], 0x3000);
    CHECK_EQ(cpu.r[4], 1);
    CHECK_EQ(cpu.r[5], 2);
    CHECK_EQ(cpu.r[6], 3);
    CHECK_EQ(cpu.r[15], 0x1040);
    steps(1);
    CHECK_EQ(cpu.r[7], 7);

    /* STMIB / LDMDA without writeback, and STM with PC (stores addr + 12) */
    uint32_t q[] = {
        /* 0x1000 */ dpi(MOV, 0, 0, 0, 12, 0x40),             /* r0 = 0x4000 */
        /* 0x1004 */ dpi(MOV, 0, 0, 1, 0, 0x11),
        /* 0x1008 */ dpi(MOV, 0, 0, 2, 0, 0x22),
        /* 0x100C */ ldm(1, 1, 0, 0, 0, 0, 0x8006),           /* stmib r0, {r1, r2, pc} */
        /* 0x1010 */ ldm(0, 0, 0, 0, 1, 0, 0x0018),           /* ldmda r0, {r3, r4}: from 0x3FFC */
    };
    load(q, (int)(sizeof q / sizeof q[0]));
    w32(0x3FFC, 0xAAAA);
    w32(0x4000, 0xBBBB);
    start(ARM7_SVC | ARM7_I | ARM7_F);
    steps(4);
    CHECK_EQ(r32(0x4004), 0x11);
    CHECK_EQ(r32(0x4008), 0x22);
    CHECK_EQ(r32(0x400C), 0x100C + 12);
    CHECK_EQ(cpu.r[0], 0x4000);
    steps(1);
    CHECK_EQ(cpu.r[3], 0xAAAA);
    CHECK_EQ(cpu.r[4], 0xBBBB);
}

static void test_branch_mul(void) {
    uint32_t p[] = {
        /* 0x1000 */ dpi(MOV, 0, 0, 0, 0, 0),
        /* 0x1004 */ dpi(CMP, 1, 0, 0, 0, 0),
        /* 0x1008 */ branch(0x1008, 0x1020, 0, 0x10000000u),   /* bne: not taken */
        /* 0x100C */ branch(0x100C, 0x1030, 1, AL),            /* bl 0x1030 */
        /* 0x1010 */ dpi(MOV, 0, 0, 5, 0, 0x55),
        /* 0x1014 */ branch(0x1014, 0x1014, 0, AL),            /* b . */
    };
    load(p, (int)(sizeof p / sizeof p[0]));
    w32(0x1030, dpi(ADD, 0, 0, 0, 0, 1));
    w32(0x1034, dpr(MOV, 0, 0, 15, 0, LSL, 14));              /* mov pc, lr */
    start(ARM7_SVC | ARM7_I | ARM7_F);
    steps(3);
    CHECK_EQ(cpu.r[15], 0x100C);
    steps(1);
    CHECK_EQ(cpu.r[15], 0x1030);
    CHECK_EQ(cpu.r[14], 0x1010);
    steps(2);
    CHECK_EQ(cpu.r[15], 0x1010);
    CHECK_EQ(cpu.r[0], 1);
    steps(2);
    CHECK_EQ(cpu.r[5], 0x55);
    CHECK_EQ(cpu.r[15], 0x1014);
    /* backward branch with a negative offset */
    w32(0x1100, branch(0x1100, 0x1000, 0, AL));
    cpu.r[15] = 0x1100;
    steps(1);
    CHECK_EQ(cpu.r[15], 0x1000);

    uint32_t q[] = {
        dpi(MVN, 0, 0, 0, 0, 0),               /* r0 = -1 */
        dpi(MOV, 0, 0, 1, 0, 7),
        mul(0, 1, 2, 0, 1, 0),                 /* muls r2 = r0 * r1 = -7: N */
        dpi(MOV, 0, 0, 3, 0, 10),
        mul(1, 0, 4, 3, 1, 1),                 /* mla r4 = 7 * 7 + 10 = 59 */
        mull(0, 0, 0, 6, 5, 1, 0),             /* umull r5,r6 = 0xFFFFFFFF * 7 */
        mull(1, 0, 0, 8, 7, 1, 0),             /* smull r7,r8 = -1 * 7 = -7 */
        mull(1, 1, 1, 8, 7, 1, 1),             /* smlals r7,r8 += 7*7 -> 42 */
    };
    load(q, (int)(sizeof q / sizeof q[0]));
    start(ARM7_SVC | ARM7_I | ARM7_F);
    steps(3);
    CHECK_EQ(cpu.r[2], (uint32_t)-7);
    CHECK(cpu.cpsr & ARM7_N, "muls N");
    steps(2);
    CHECK_EQ(cpu.r[4], 59);
    steps(1);
    CHECK_EQ(cpu.r[5], 0xFFFFFFF9u);
    CHECK_EQ(cpu.r[6], 6);
    steps(1);
    CHECK_EQ(cpu.r[7], 0xFFFFFFF9u);
    CHECK_EQ(cpu.r[8], 0xFFFFFFFFu);
    steps(1);
    CHECK_EQ(cpu.r[7], 42);
    CHECK_EQ(cpu.r[8], 0);
    CHECK(!(cpu.cpsr & (ARM7_N | ARM7_Z)), "smlals flags");
}

static void test_modes_fiq(void) {
    /* vectors: FIQ at 0x1C handler at 0x1C itself; SWI at 0x08 */
    w32(0x08, dpi(MOV, 0, 0, 12, 0, 0x5A));                   /* svc: r12 = 0x5A */
    w32(0x0C, dpr(MOV, 1, 0, 15, 0, LSL, 14));                /* movs pc, lr (return from SWI) */
    w32(0x1C, dpi(MOV, 0, 0, 8, 0, 0x88));                    /* fiq: r8_fiq = 0x88 */
    w32(0x20, dpi(MOV, 0, 0, 0, 12, 0x80) | 0u);              /* r0 = 0x8000 */
    w32(0x24, dpi(SUB, 1, 14, 15, 0, 4));                     /* subs pc, lr, #4 */
    uint32_t p[] = {
        /* 0x1000 */ dpi(MOV, 0, 0, 13, 12, 0x50),            /* svc sp = 0x5000 */
        /* 0x1004 */ MSR_CPSR_C_IMM(0x11 | 0x80),             /* -> FIQ mode, I set, F clear */
        /* 0x1008 */ dpi(MOV, 0, 0, 13, 12, 0x60),            /* fiq sp = 0x6000 */
        /* 0x100C */ dpi(MOV, 0, 0, 8, 0, 0x18),              /* fiq r8 */
        /* 0x1010 */ MSR_CPSR_C_IMM(0x10),                    /* -> USR, I/F clear */
        /* 0x1014 */ dpi(MOV, 0, 0, 8, 0, 0x08),              /* usr r8 */
        /* 0x1018 */ MRS_CPSR(9),
        /* 0x101C */ MSR_CPSR_F_IMM(4, 0xF0),                 /* flags NZCV = 1111 (0xF0 ror 8) */
        /* 0x1020 */ dpi(MOV, 0, 0, 1, 0, 1),                 /* <- FIQ arrives before this */
        /* 0x1024 */ 0xEF000000u | 0x12,                      /* swi 0x12 */
        /* 0x1028 */ dpi(MOV, 0, 0, 2, 0, 2),
    };
    load(p, (int)(sizeof p / sizeof p[0]));
    start(ARM7_SVC | ARM7_I | ARM7_F);
    steps(2);
    CHECK_EQ(cpu.cpsr & 0x1F, ARM7_FIQ);
    CHECK_EQ(cpu.r[13], 0);                                  /* fresh fiq bank */
    steps(2);
    CHECK_EQ(cpu.r[13], 0x6000);
    CHECK_EQ(cpu.r[8], 0x18);
    steps(2);
    CHECK_EQ(cpu.cpsr & 0x1F, ARM7_USR);
    CHECK_EQ(cpu.r[8], 8);
    CHECK_EQ(cpu.r[13], 0);                                  /* usr bank */
    steps(1);
    CHECK_EQ(cpu.r[9], ARM7_USR);
    steps(1);
    CHECK_EQ(cpu.cpsr, 0xF0000000u | ARM7_USR);
    /* USR mode cannot change the control byte */
    w32(0x1100, MSR_CPSR_C_IMM(0x13));
    uint32_t pc_save = cpu.r[15];
    cpu.r[15] = 0x1100;
    steps(1);
    CHECK_EQ(cpu.cpsr & 0x1F, ARM7_USR);
    cpu.r[15] = pc_save;

    /* FIQ entry */
    arm7_set_fiq(&cpu, 1);
    steps(1);
    CHECK_EQ(cpu.cpsr & 0x1F, ARM7_FIQ);
    CHECK_EQ(cpu.r[15], 0x1C);
    CHECK_EQ(cpu.r[14], 0x1024);                             /* next instruction + 4 */
    CHECK_EQ(cpu.spsr, 0xF0000000u | ARM7_USR);
    CHECK((cpu.cpsr & (ARM7_I | ARM7_F)) == (ARM7_I | ARM7_F), "FIQ masks I and F");
    CHECK_EQ(cpu.r[8], 0x18);                                /* fiq bank r8 */
    CHECK_EQ(cpu.r[13], 0x6000);
    arm7_set_fiq(&cpu, 0);
    steps(3);
    CHECK_EQ(cpu.r[15], 0x1020);
    CHECK_EQ(cpu.cpsr, 0xF0000000u | ARM7_USR);
    CHECK_EQ(cpu.r[8], 8);                                   /* usr r8 back */
    CHECK_EQ(cpu.r[0], 0x8000);                              /* r0 is not banked */
    /* FIQ masked by F: no entry */
    arm7_set_cpsr(&cpu, cpu.cpsr | ARM7_F);
    arm7_set_fiq(&cpu, 1);
    steps(1);
    CHECK_EQ(cpu.r[15], 0x1024);
    CHECK_EQ(cpu.r[1], 1);
    arm7_set_fiq(&cpu, 0);
    /* SWI: SVC mode, vector 8, LR = next, return with MOVS PC, LR */
    steps(1);
    CHECK_EQ(cpu.cpsr & 0x1F, ARM7_SVC);
    CHECK_EQ(cpu.r[15], 0x08);
    CHECK_EQ(cpu.r[14], 0x1028);
    CHECK_EQ(cpu.r[13], 0x5000);                             /* svc bank kept */
    steps(2);
    CHECK_EQ(cpu.r[12], 0x5A);
    CHECK_EQ(cpu.r[15], 0x1028);
    CHECK_EQ(cpu.cpsr & 0x1F, ARM7_USR);
    steps(1);
    CHECK_EQ(cpu.r[2], 2);
    /* MRS SPSR in SVC */
    arm7_set_cpsr(&cpu, ARM7_SVC | ARM7_I | ARM7_F);
    w32(0x1200, MRS_SPSR(3));
    cpu.r[15] = 0x1200;
    steps(1);
    CHECK_EQ(cpu.r[3], (0xF0000000u | ARM7_USR | ARM7_F));
}

static void test_conditions(void) {
    /* every condition against a few flag sets */
    static const struct { uint32_t flags; uint16_t taken; } cases[] = {
        /* bit c set if condition c passes */
        {0, 0x0001u << 1 | 1u << 3 | 1u << 5 | 1u << 7 | 1u << 9 | 1u << 10 | 1u << 12 | 1u << 14},
        {ARM7_Z | ARM7_C, 1u << 0 | 1u << 2 | 1u << 5 | 1u << 7 | 1u << 9 | 1u << 10 | 1u << 13 | 1u << 14},
        {ARM7_N, 1u << 1 | 1u << 3 | 1u << 4 | 1u << 7 | 1u << 9 | 1u << 11 | 1u << 13 | 1u << 14},
        {ARM7_C, 1u << 1 | 1u << 2 | 1u << 5 | 1u << 7 | 1u << 8 | 1u << 10 | 1u << 12 | 1u << 14},
        {ARM7_N | ARM7_V, 1u << 1 | 1u << 3 | 1u << 4 | 1u << 6 | 1u << 9 | 1u << 10 | 1u << 12 | 1u << 14},
    };
    for (size_t k = 0; k < sizeof cases / sizeof cases[0]; k++) {
        for (uint32_t c = 0; c < 15; c++) {
            w32(0x1000, (c << 28) | 0x03A00001u);   /* movcc r0, #1 */
            start(ARM7_SVC | ARM7_I | ARM7_F | cases[k].flags);
            cpu.r[0] = 0;
            steps(1);
            int expect = (cases[k].taken >> c) & 1;
            CHECK((int)cpu.r[0] == expect, "cond %u flags 0x%08X: got %u", c, cases[k].flags, cpu.r[0]);
        }
    }
}

static void test_undefined(void) {
    w32(0x04, dpi(MOV, 0, 0, 0, 0, 0x44));
    w32(0x1000, 0xE7F000F0u);   /* permanently undefined */
    start(ARM7_SVC | ARM7_I | ARM7_F);
    steps(1);
    CHECK_EQ(cpu.cpsr & 0x1F, ARM7_UND);
    CHECK_EQ(cpu.r[15], 0x04);
    CHECK_EQ(cpu.r[14], 0x1004);
    CHECK(cpu.undefined >= 1, "undefined count");
    /* arm7_run spends at least the requested cycles */
    w32(0x1000, branch(0x1000, 0x1000, 0, AL));
    start(ARM7_SVC | ARM7_I | ARM7_F);
    int spent = arm7_run(&cpu, 100 * ARM7_COST_ONE);
    CHECK(spent >= 100 * ARM7_COST_ONE && spent < 104 * ARM7_COST_ONE, "arm7_run spent %d", spent);
}

/* per-instruction costs in eighths under both models: the current model's
 * whole cycles, and the console's (65 per access, 32 per internal cycle,
 * the S/N/I counts as probe disc 10 measured them: hardware-probes.md
 * "Probe disc 10 on hardware", each class's cycles per instruction there
 * in the comment) */
static int cost_of(uint32_t instr, uint32_t rs_value, uint32_t base) {
    w32(0x1000, instr);
    start(ARM7_SVC | ARM7_I | ARM7_F);   /* Z clear: EQ is false */
    cpu.r[1] = base;
    cpu.r[2] = rs_value;
    return arm7_step(&cpu);
}
static void test_costs(void) {
    enum { A = 65, I = 32 };
    static const struct { const char *name; uint32_t instr, rs, base; int cur, hw; } k[] = {
        {"mov r0,r0", 0xE1A00000u, 0, 0x2000, 8, A},                           /* ALU 8.1 */
        {"moveq (false)", 0x01A00000u, 0, 0x2000, 8, A},                       /* 8.1 */
        {"mov r0,r0,lsl r2", 0xE1A00210u, 0, 0x2000, 16, A + I},               /* 12.1 */
        {"b .", 0xEAFFFFFEu, 0, 0x2000, 24, 3 * A},                            /* 24.4 */
        {"ldr r0,[r1]", 0xE5910000u, 0, 0x2000, 24, 2 * A + I},                /* 20.2 */
        {"ldr r0,[r1] (AICA common)", 0xE5910000u, 0, 0x802800, 24, 2 * A + I}, /* 20.2 */
        {"ldr r0,[r1] (L)", 0xE5910000u, 0, 0x802D00, 24, A + I},              /* 12.0: a free data access */
        {"ldrb r0,[r1] (L)", 0xE5D10000u, 0, 0x802D00, 24, A + I},
        {"str r0,[r1]", 0xE5810000u, 0, 0x2000, 16, 2 * A},                    /* 16.3 */
        {"ldmia r1,{r2-r9}", 0xE89103FCu, 0, 0x2000, 80, 9 * A + I},           /* 76.9 */
        {"stmia r1,{r2-r9}", 0xE88103FCu, 0, 0x2000, 80, 9 * A},
        {"mul r0,r1,r2 (Rs=3)", 0xE0000291u, 3, 0x2000, 24, A + I},            /* 12.0 */
        {"mul r0,r1,r2 (Rs=0x12345)", 0xE0000291u, 0x12345, 0x2000, 24, A + 3 * I},   /* 20.1 */
        {"mul r0,r1,r2 (Rs=-2)", 0xE0000291u, 0xFFFFFFFEu, 0x2000, 24, A + 4 * I},
        {"mul r0,r1,r2 (Rs=-1)", 0xE0000291u, 0xFFFFFFFFu, 0x2000, 24, A + 4 * I},    /* 24.1: no all-ones exit */
        {"mla r0,r1,r2,r3 (Rs=3)", 0xE0203291u, 3, 0x2000, 24, A + I},        /* 12.0: as MUL */
        {"umull r0,r3,r1,r2 (Rs=-2)", 0xE0830291u, 0xFFFFFFFEu, 0x2000, 32, A + 4 * I},
        {"umull r0,r3,r1,r2 (Rs=3)", 0xE0830291u, 3, 0x2000, 32, A + I},       /* 12.1 */
        {"umlal r0,r3,r1,r2 (Rs=3)", 0xE0A30291u, 3, 0x2000, 32, A + I},
        {"smull r0,r3,r1,r2 (Rs=-2)", 0xE0C30291u, 0xFFFFFFFEu, 0x2000, 32, A + I},  /* signed: all-ones exit */
        {"swp r0,r3,[r1]", 0xE1010093u, 0, 0x2000, 32, 3 * A},                 /* 24.4 */
    };
    for (int model = 0; model < 2; model++) {
        arm7_set_cost_model(model ? ARM7_COST_HW : ARM7_COST_CURRENT);
        for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++) {
            int c = cost_of(k[i].instr, k[i].rs, k[i].base), want = model ? k[i].hw : k[i].cur;
            CHECK(c == want, "%s cost %d, want %d (%s model)", k[i].name, c, want, model ? "hw" : "current");
        }
        /* FIQ entry (the handler's first instruction is charged on its own):
         * 3 cycles in the current model, 1A in the console's (fitted) */
        w32(0x1000, 0xE1A00000u);
        start(ARM7_SVC | ARM7_I);
        arm7_set_fiq(&cpu, 1);
        int c = arm7_step(&cpu), want = model ? A : 24;
        arm7_set_fiq(&cpu, 0);
        CHECK(c == want && (cpu.cpsr & 0x1F) == ARM7_FIQ, "FIQ entry cost %d, want %d (%s model)", c, want,
              model ? "hw" : "current");
    }
    arm7_set_cost_model(ARM7_COST_CURRENT);
}

int main(void) {
    arm7_bus bus = {NULL, io_r32, io_r16, io_r8, io_w32, io_w16, io_w8};
    arm7_init(&cpu, ram, RAM_SIZE - 1, 0x800000u, &bus);
    test_costs();
    test_dp_flags();
    test_shifter();
    test_transfers();
    test_block();
    test_branch_mul();
    test_modes_fiq();
    test_conditions();
    test_undefined();
    printf("test_arm7: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
