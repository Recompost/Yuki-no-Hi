/* The watchdog's signs of a game that stopped (watchdog.c), on synthetic
 * vblanks: SR.BL held, a storm of calls to no code (D2 build 2's lock-up),
 * no renders; and what must not count (BL set now and then, a few stray
 * calls, a load from an earlier state, gaps below the limit). */
#include "watchdog.h"

#include <stdio.h>
#include <string.h>

#define SR_BL 0x10000000u
static int fails;
#define CHECK(cond, what) do { if (!(cond)) { printf("FAIL: %s\n", what); fails++; } } while (0)

/* runs vblanks from..to (renders: +1 a vblank if draw); returns the vblank it fired at, 0 if none */
static uint64_t run(uint64_t from, uint64_t to, uint32_t sr, int draw, uint64_t *renders, int syscalls_per_vb) {
    char why[256];
    for (uint64_t v = from; v <= to; v++) {
        for (int k = 0; k < syscalls_per_vb; k++) watchdog_unknown_syscall(0x200, 0x8C010F00);
        if (draw) (*renders)++;
        if (watchdog_vblank(sr, v, *renders, why, sizeof why)) return v;
    }
    return 0;
}

int main(void) {
    uint64_t r = 0, v;
    char why[256];

    /* off: nothing fires */
    watchdog_reset(0);
    CHECK(run(1, 5000, SR_BL, 0, &r, 10) == 0, "disabled watchdog fired");

    /* healthy: drawing, BL set every other vblank, a stray call now and then */
    watchdog_reset(1);
    r = 0;
    for (v = 1; v <= 20000; v++) {
        if (v % 500 == 0) watchdog_unknown_syscall(0x9, 0x8C010F0C);
        r++;
        if (watchdog_vblank(v % 2 ? SR_BL : 0, v, r, why, sizeof why)) break;
    }
    CHECK(v > 20000, "a healthy game was found dead");

    /* SR.BL held */
    watchdog_reset(1);
    r = 0;
    v = run(1, 1000, 0, 1, &r, 0);
    v = run(1001, 3000, SR_BL, 1, &r, 0);
    CHECK(v == 1000 + WD_BL_VBLANKS, "SR.BL held: not found at the expected vblank");
    CHECK(strstr(watchdog_reason(), "SR.BL") != NULL, "SR.BL: reason");
    CHECK(run(3001, 3100, SR_BL, 1, &r, 0) == 0, "fired twice");

    /* the build-2 lock-up: the main loop calls 0x200 / 0x9 every frame */
    watchdog_reset(1);
    r = 0;
    run(1, 600, 0, 1, &r, 0);
    v = run(601, 2000, 0, 1, &r, 2);
    CHECK(v && v <= 601 + WD_SYSCALL_WINDOW, "syscall storm not found within its window");
    CHECK(strstr(watchdog_reason(), "0x00000200") != NULL, "syscall storm: reason names the target");

    /* no renders */
    watchdog_reset(1);
    r = 0;
    run(1, 100, 0, 1, &r, 0);
    v = run(101, 100000, 0, 0, &r, 0);
    CHECK(v >= 100 + (uint64_t)(WD_NORENDER_S * 59.94) - 1 && v <= 100 + (uint64_t)(WD_NORENDER_S * 59.94) + 1,
          "no renders: not found at the limit");
    CHECK(watchdog_longest_gap() + 1 >= (uint64_t)(WD_NORENDER_S * 59.94), "longest gap");

    /* gaps under the limit, and a load from an earlier state (vblanks go back) */
    watchdog_reset(1);
    r = 0;
    run(1, 100, 0, 1, &r, 0);
    CHECK(run(101, 101 + (uint64_t)(WD_NORENDER_S * 59.94) - 60, 0, 0, &r, 0) == 0, "a gap under the limit fired");
    r += 5;
    CHECK(watchdog_vblank(0, 50, r, why, sizeof why) == 0, "a load from an earlier state fired");
    CHECK(run(51, 300, SR_BL, 1, &r, 0) == 0, "BL after a load: fired too early");

    printf("test_watchdog: %s\n", fails ? "FAILED" : "passed");
    return fails ? 1 : 0;
}
