/* The stack-drift check at the safe points (stackdrift.c, coverage.h): a few
 * R15 values that come back (fibers, loading loops) are quiet; a new value
 * every time (a callee that did not come back with R15 where it was) is
 * reported once per safe point. */
#include "coverage.h"
#include "sh4.h"

#include <stdio.h>
#include <stdlib.h>

static int g_fail;
#define CHECK(c, ...)                         \
    do {                                      \
        if (!(c)) {                           \
            printf("FAIL: " __VA_ARGS__);     \
            printf("\n");                     \
            g_fail = 1;                       \
        }                                     \
    } while (0)

int main(void) {
    sh4_ctx *c = (sh4_ctx *)calloc(1, sizeof *c);
    if (!c) return 1;
    /* a safe point reached from four places, many times: quiet */
    for (int i = 0; i < 400; i++) {
        c->r[15] = 0x8C00F3ECu - 0x40u * (uint32_t)(i % 4);
        sh4rt_stack_drift_point(c, 0x8C010D12u);
    }
    CHECK(sh4rt_stack_drift_count() == 0, "four R15 values that come back were reported");
    /* another safe point whose R15 rises 28 bytes each time (D2's coroutine
     * restore before --unwinds): reported once, after 16 values */
    for (int i = 0; i < 16; i++) {
        c->r[15] = 0x8C00F000u + 28u * (uint32_t)i;
        sh4rt_stack_drift_point(c, 0x8C05E650u);
    }
    CHECK(sh4rt_stack_drift_count() == 0, "16 values are still within the limit");
    for (int i = 16; i < 40; i++) {
        c->r[15] = 0x8C00F000u + 28u * (uint32_t)i;
        sh4rt_stack_drift_point(c, 0x8C05E650u);
    }
    CHECK(sh4rt_stack_drift_count() == 1, "the drift reported once (got %u)", sh4rt_stack_drift_count());
    /* the first safe point is still quiet */
    c->r[15] = 0x8C00F3ECu;
    sh4rt_stack_drift_point(c, 0x8C010D12u);
    CHECK(sh4rt_stack_drift_count() == 1, "the quiet safe point stayed quiet");
    free(c);
    printf(g_fail ? "FAIL\n" : "PASS\n");
    return g_fail;
}
