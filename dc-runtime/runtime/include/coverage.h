/* Control-flow checks shared by every game (docs/DEVELOPING.md "Control-flow
 * checks"):
 *
 *   coverage    which translated functions ran (coverage.c):
 *               ILLBLEED_COVERAGE=<file> writes the map at exit;
 *               tools/coverage_merge.py merges maps.
 *   stack drift R15 at each save-state safe point (stackdrift.c): the
 *               per-frame function runs on the same stack every frame, give or
 *               take the few fibers or tasks that reach it, so a new value
 *               every frame means a callee that did not come back to its
 *               caller with R15 where it was (D2's coroutine restore before
 *               recomp.py --unwinds).  "[stack] ... drifting" once per safe
 *               point; tests fail on it.
 *
 * Code that runs without a translation is reported by the interpreter
 * ("[interp] no translated function at", once per address). */
#ifndef SH4RT_COVERAGE_H
#define SH4RT_COVERAGE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct sh4_ctx;

void sh4rt_coverage_init(void);       /* main: reads ILLBLEED_COVERAGE */
uint32_t sh4rt_coverage_ran(void);    /* translated functions that ran so far */

/* every save-state safe point (savestate.c sh4rt_ss_point) */
void sh4rt_stack_drift_point(const struct sh4_ctx *c, uint32_t entry);
uint32_t sh4rt_stack_drift_count(void);   /* safe points found drifting */

#ifdef __cplusplus
}
#endif

#endif
