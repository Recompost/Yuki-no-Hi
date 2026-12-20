/* SH-4 interpreter fallback (runtime/src/interp.c).
 *
 * When sh4_call() lands on a RAM address that has no translated function,
 * the code there is interpreted instead, with the same semantics as the
 * translator (recomp/emit.py): sh4_interp_run(c, pc) behaves exactly like a
 * generated  void sub_<pc>(sh4_ctx *c)  would.  Calls (BSR/BSRF/JSR) to
 * translated functions run natively; calls to untranslated code go through
 * sh4_call() again (which nests the interpreter).  RTS returns from the
 * current invocation, RTE calls sh4_rte() and returns, JMP/BRAF to a
 * translated entry tail-call it, otherwise interpretation continues there.
 *
 * Every entry point is reported once on stderr and appended (deduplicated,
 * also across runs) to $ILLBLEED_INTERP_LOG (default interp_entries.txt in
 * the working directory) so it can be added to config/extra_functions.txt.
 * ILLBLEED_INTERP=0 disables the fallback (sh4_call then reports the call as
 * unresolved, as before). */
#ifndef SH4INTERP_H
#define SH4INTERP_H

#include "sh4.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Interpret guest code at pc as if it were the translated sub_<pc>(c). */
void sh4_interp_run(sh4_ctx *c, uint32_t pc);

/* Builds the 64K-entry decoder now (main.c, at start-up) rather than at the
 * first interpreted call, which is on the emulation thread in the middle of
 * play (review 4 B-7: a 71.6 ms field).  Idempotent; returns its host time
 * in ms. */
double sh4_interp_init(void);

/* 1 if the fallback is enabled (ILLBLEED_INTERP != 0) */
int sh4_interp_enabled(void);

/* 1 if target is a main-RAM address (P0/P1/P2 alias of 0x8C010000-0x8CFFFFFF)
 * the interpreter may run */
int sh4_interp_can_run(uint32_t target);

/* Called by sh4_call for a target without translated code: if the fallback
 * is enabled, the target is interpretable and holds a legal instruction,
 * logs the entry point (once) and interprets it; returns 1.  Otherwise
 * returns 0 and does nothing. */
int sh4_interp_fallback(sh4_ctx *c, uint32_t target);

/* statistics: distinct entry points logged, interpreter invocations,
 * instructions interpreted */
void sh4_interp_stats(uint64_t *entries, uint64_t *calls, uint64_t *insns);
/* the interp_entries.txt this session appends to (NULL until the first entry) */
const char *sh4_interp_log_path(void);

/* Decoder access (tests): the decode.py mnemonic of opcode op (NULL if
 * illegal) and its fields. */
const char *sh4_interp_decode(uint32_t op, int *n, int *m, int *imm);

#ifdef __cplusplus
}
#endif
#endif
