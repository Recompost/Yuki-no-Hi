/* ARM7DI interpreter for the AICA sound CPU (ARMv4, ARM state only).
 *
 * Ported from IllbleedRecomp (MIT License, Copyright (c) 2026 Illbleed
 * Recompiled), legacy/aica/arm7.{hpp,cpp}; see THIRD_PARTY_NOTICES.md.
 *
 * Covers data processing, MUL/MLA, UMULL/UMLAL/SMULL/SMLAL, LDR/STR(B),
 * LDRH/STRH/LDRSB/LDRSH, LDM/STM (incl. S bit), SWP(B), MRS/MSR, SWI, FIQ
 * and the undefined-instruction trap.  No Thumb (MANATEE.DRV has no BX), no
 * coprocessors, no IRQ line (the AICA only drives FIQ).
 *
 * Memory: addresses below ram_limit hit `ram` directly (masked by ram_mask);
 * everything else goes through the bus callbacks.
 */
#ifndef ARM7_H
#define ARM7_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    ARM7_USR = 0x10, ARM7_FIQ = 0x11, ARM7_IRQ = 0x12, ARM7_SVC = 0x13,
    ARM7_ABT = 0x17, ARM7_UND = 0x1B, ARM7_SYS = 0x1F
};
#define ARM7_N 0x80000000u
#define ARM7_Z 0x40000000u
#define ARM7_C 0x20000000u
#define ARM7_V 0x10000000u
#define ARM7_I 0x00000080u
#define ARM7_F 0x00000040u

typedef struct arm7_bus {
    void *user;
    uint32_t (*read32)(void *user, uint32_t a);   /* a is word aligned */
    uint16_t (*read16)(void *user, uint32_t a);   /* a is halfword aligned */
    uint8_t (*read8)(void *user, uint32_t a);
    void (*write32)(void *user, uint32_t a, uint32_t v);
    void (*write16)(void *user, uint32_t a, uint16_t v);
    void (*write8)(void *user, uint32_t a, uint8_t v);
} arm7_bus;

typedef struct arm7 {
    uint32_t r[16];          /* r[15] = address of the next instruction to fetch */
    uint32_t cpsr, spsr;
    uint32_t bank13[6][2];   /* r13/r14 per bank: usr/sys, fiq, irq, svc, abt, und */
    uint32_t spsr_bank[6];
    uint32_t usr8[5], fiq8[5];
    int fiq_line;
    uint8_t *ram;            /* fast path: [0, ram_limit) -> ram[a & ram_mask] */
    uint32_t ram_mask, ram_limit;
    arm7_bus bus;
    uint64_t instructions, undefined;
} arm7;

void arm7_init(arm7 *a, uint8_t *ram, uint32_t ram_mask, uint32_t ram_limit, const arm7_bus *bus);
void arm7_reset(arm7 *a);                 /* SVC mode, I and F set, PC = 0 */
void arm7_set_fiq(arm7 *a, int line);
void arm7_set_cpsr(arm7 *a, uint32_t v);  /* switches register banks */
/* Cycle costs are in eighths of an ARM cycle (the AICA gives the ARM 512
 * cycles = 512 * ARM7_COST_ONE per sample).  The model is global:
 * ARM7_COST_CURRENT (the default, unchanged behaviour) or ARM7_COST_HW (the
 * per-access and per-internal-cycle weights measured on hardware). */
#define ARM7_COST_ONE 8
enum { ARM7_COST_CURRENT = 0, ARM7_COST_HW = 1 };
void arm7_set_cost_model(int model);
int arm7_cost_model(void);
/* runs until at least `cycles` (eighths) were spent; returns what was spent */
int arm7_run(arm7 *a, int cycles);
/* as arm7_run, but also stops after any instruction that leaves the next
 * PC at stop_pc (*hit = 1); returns cycles spent */
int arm7_run_to(arm7 *a, int cycles, uint32_t stop_pc, int *hit);
int arm7_step(arm7 *a);                   /* one instruction (or FIQ entry); returns its cost */

#ifdef __cplusplus
}
#endif
#endif
