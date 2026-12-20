/* Ahead-of-time translated ARM7 code (the AICA sound driver) with the
 * interpreter (arm7.c) as the fallback.
 *
 * recomp/arm7_recomp.py translates a driver image (Illbleed: MANATEE.DRV,
 * loaded at sound-RAM 0) at build time into C: one function per chunk of
 * contiguous instruction words, every instruction an entry point, each
 * instruction the interpreter's own arm7_exec() specialised on its constant
 * word (arm7_exec.h), so results, cycle costs, bus accesses and their order
 * are the interpreter's by construction.  Translated code stops at exactly
 * the instruction where the interpreter's arm7_run would stop (cycle budget),
 * returns to the dispatcher whenever an FIQ could become deliverable (after
 * any load/store, MSR, exception or CPSR restore) and after any store into
 * an instruction word of the translation.
 *
 * A chunk is used only while every one of its instruction words in sound
 * RAM equals the word it was translated from: checked before each AICA batch
 * (catches SH-4, DMA and save-state writes) and after any ARM store into a
 * translated word.  Anything else (other code, an unknown entry point, a
 * modified chunk, FIQ entry) runs in the interpreter.
 *
 * ILLBLEED_ARM7=interp forces the interpreter; ILLBLEED_ARM7=lockstep runs
 * the interpreter and the translation side by side on every arm7x_run and
 * reports any difference (registers, cycles, bus accesses, sound-RAM
 * stores); ILLBLEED_ARM7_COVERAGE=<file> writes the entry points the
 * interpreter had to take inside the driver image (candidates for
 * config/arm7_entries.txt).
 */
#ifndef ARM7X_H
#define ARM7X_H

#include "arm7.h"

#ifdef __cplusplus
extern "C" {
#endif

/* translated code: runs from a->r[15] (an instruction of the chunk; head:
 * its first word) until the budget is spent or control leaves; returns the
 * new `spent` */
typedef int (*arm7x_fn)(arm7 *a, int spent, int cycles, int head);

typedef struct arm7x_chunk {
    uint32_t lo, hi;        /* instruction words [lo, hi) (byte addresses) */
    arm7x_fn fn;
} arm7x_chunk;

typedef struct arm7x_image {
    const char *name;       /* source file name, NULL when none was translated */
    uint32_t size;          /* image bytes, loaded at sound-RAM 0 */
    uint64_t hash;          /* FNV-1a 64 of the image */
    const uint32_t *words;  /* the image, size / 4 words */
    uint32_t nchunks;
    const arm7x_chunk *chunks;   /* ascending, disjoint */
    uint32_t ninsns;        /* translated instructions */
} arm7x_image;

/* the build's translated driver (generated at build time; name NULL if none) */
extern const arm7x_image arm7x_builtin_image;

enum { ARM7X_INTERP = 0, ARM7X_TRANSLATED = 1, ARM7X_LOCKSTEP = 2 };

/* reads ILLBLEED_ARM7 / ILLBLEED_ARM7_COVERAGE; img may have no chunks */
void arm7x_init(arm7 *a, const arm7x_image *img);
int arm7x_mode(void);
void arm7x_set_mode(int mode);       /* tests */
/* before each batch of arm7x_run calls: re-check the chunks' words */
void arm7x_verify(void);
/* the ARM was released from reset: log whether the image in sound RAM is the translated one */
void arm7x_on_reset(void);
/* as arm7_run (same stopping point, same results) */
int arm7x_run(arm7 *a, int cycles);

typedef struct arm7x_stats {
    uint64_t translated, interpreted;    /* instructions */
    uint64_t dispatches, uncovered_entries, invalidations, verifies;
    uint64_t ls_runs, ls_instructions, ls_diffs;
    uint32_t valid_chunks, nchunks;
} arm7x_stats;
void arm7x_get_stats(arm7x_stats *s);
void arm7x_summary(void);            /* prints the counters to stderr */

#ifdef __cplusplus
}
#endif
#endif
