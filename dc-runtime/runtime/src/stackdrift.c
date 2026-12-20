/* Stack drift at the save-state safe points (coverage.h).
 *
 * A safe point is a per-frame function (config/<game>/savestate.txt
 * "point"); it is reached from a handful of places (the main loop, a loading
 * loop, a fiber), so R15 at its entry takes a handful of values.  A callee
 * that does not come back to its caller with R15 where it was (D2's
 * coroutine restore before recomp.py --unwinds: +28 bytes per restore) gives
 * it a new value each time, until the stack runs into the exception vectors.
 * So: the distinct R15 values at each safe point are kept, and when one
 * takes more than DRIFT_VALUES of them it is reported once ("[stack]") with
 * the range.  Only a log line: nothing in the emulation changes. */
#include "coverage.h"
#include "sh4.h"
#include "sh4rt.h"   /* holly_raise_count: the vblank in the message */

#include <stdio.h>

#define DRIFT_POINTS 8
#define DRIFT_VALUES 16

static struct {
    uint32_t entry;
    uint32_t n;
    uint32_t v[DRIFT_VALUES];
    int told;
} g_pt[DRIFT_POINTS];
static uint32_t g_drifting;

void sh4rt_stack_drift_point(const sh4_ctx *c, uint32_t entry) {
    int k = 0;
    while (k < DRIFT_POINTS && g_pt[k].entry && g_pt[k].entry != entry) k++;
    if (k == DRIFT_POINTS) return;
    if (!g_pt[k].entry) g_pt[k].entry = entry;
    if (g_pt[k].told) return;
    uint32_t sp = c->r[15];
    for (uint32_t i = 0; i < g_pt[k].n; i++)
        if (g_pt[k].v[i] == sp) return;
    if (g_pt[k].n < DRIFT_VALUES) {
        g_pt[k].v[g_pt[k].n++] = sp;
        return;
    }
    uint32_t lo = sp, hi = sp;
    for (uint32_t i = 0; i < g_pt[k].n; i++) {
        if (g_pt[k].v[i] < lo) lo = g_pt[k].v[i];
        if (g_pt[k].v[i] > hi) hi = g_pt[k].v[i];
    }
    g_pt[k].told = 1;
    g_drifting++;
    fprintf(stderr,
            "[stack] vblank %llu: the stack is drifting: R15 at the safe point 0x%08X has taken %d different values "
            "(0x%08X..0x%08X, now 0x%08X): a callee that did not return to its caller with R15 where it was? "
            "(tools/scan_stack_pr.py)\n",
            (unsigned long long)holly_raise_count(0, 3), entry, DRIFT_VALUES + 1, lo, hi, sp);
}

uint32_t sh4rt_stack_drift_count(void) { return g_drifting; }
