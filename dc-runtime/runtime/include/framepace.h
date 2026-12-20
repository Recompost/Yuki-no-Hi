/* "Smooth out the original's slowdowns" (hostopt smooth_slowdowns; framepace.c).
 *
 * A game paces its frames on vblank: it does a frame's work, then waits for
 * the vblank its frame interval (N fields, e.g. 2 at 30 fps) ends at.  When
 * the work runs past that vblank, the frame waits for the next one and the
 * game slows down, as on the console.  With the option on, a frame whose
 * work is still running late in its budget runs the rest of it at up to 4x
 * less cost per instruction (sh4.h cpi_d), so it makes its vblank; a frame
 * that ends before that point keeps the console's timing exactly.
 *
 * The frame comes from the game's own vsync wait: its descriptor's hooks call
 * framepace_wait_enter at the wait's entry (the frame's work is done) and
 * framepace_wait_leave at its return (the next frame's work starts).  The
 * budget is the game's interval, measured from the waits themselves (the
 * vblanks between two frame starts whose wait spanned a vblank, the smallest
 * of the last 16), counted from the vblank-in before the frame started.
 * Everything is guest time (cycles, vblank counts): no host clock, so replays
 * and the golden runs stay exact.  A game without such hooks never calls
 * these, and the option does nothing there.
 *
 * Save states: the frame in progress is a tail of the SCHED section, written
 * only while the option is on; a state without it starts with no frame open
 * (the first frame after the load is never lightened). */
#ifndef FRAMEPACE_H
#define FRAMEPACE_H

#include <stdint.h>

#include "sh4.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FRAMEPACE_EVENT "framepace"   /* its scheduler event (not in the event list of a state: sched.c) */

struct ss_io;
void framepace_init(sh4_ctx *c);              /* sched.c sh4rt_timing_init */
void framepace_wait_enter(sh4_ctx *c);        /* the game's vsync wait begins: the frame's work is done */
void framepace_wait_leave(sh4_ctx *c);        /* it returned: a frame's work begins */
void framepace_state_io(sh4_ctx *c, struct ss_io *io);   /* the SCHED section's tail */

/* the tuning (framepace.c): the target is the deadline vblank less
 * 1 / FRAMEPACE_MARGIN_DIV of a field; the lightened part starts
 * 1 / FRAMEPACE_RUN_DIV of a field before it, at 1 / FRAMEPACE_MAX_DIV of the
 * cost.  A frame whose work runs up to (MAX_DIV - 1) / RUN_DIV = half a field
 * past its target then makes its vblank; one that is done before the
 * lightened part starts is not touched.  D2 (report 205842, the option off):
 * frames of up to 1.977 fields of work make a 2-field interval, from 1.976 on
 * some take 3; its slow stretch's late frames run 1.98-2.34 fields. */
#define FRAMEPACE_MARGIN_DIV 32
#define FRAMEPACE_RUN_DIV 6
#define FRAMEPACE_MAX_DIV 4

/* tests: the boost's cost delta (16.16 above 1 cycle) for a base cpi_x, and
 * the frame interval rule (intervals[] of waited frames, newest last) */
int64_t framepace_test_cpi_d(uint32_t cpi_x);
uint32_t framepace_test_interval(const uint32_t *intervals, int n);
/* statistics (logs, tests): frames lightened, and frames that still missed */
uint64_t framepace_boosted_frames(void);
uint64_t framepace_missed_frames(void);

#ifdef __cplusplus
}
#endif
#endif
