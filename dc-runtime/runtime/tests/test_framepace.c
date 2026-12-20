/* test_framepace: "Smooth out the original's slowdowns" (framepace.c): the
 * lightened cost per instruction (sh4.h cpi_d below 1 cycle), its carried
 * fraction, and the frame interval rule.  The whole option is checked in the
 * game (d2_smooth_slowdowns*, savestate_roundtrip_d2_smooth). */
#include "framepace.h"
#include "sh4.h"

#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } \
    } while (0)

static void test_cost(void) {
    CHECK(framepace_test_cpi_d(0) == -49152);          /* 1 cycle -> a quarter */
    CHECK(framepace_test_cpi_d(3u * 65536u) == 0);     /* ILLBLEED_CPI=4 -> 1 */
    CHECK(framepace_test_cpi_d(65536u) == -32768);     /* CPI 2 -> 0.5 */

    sh4_ctx c;
    memset(&c, 0, sizeof c);
    c.cycles = 1000;
    c.cpi_d = framepace_test_cpi_d(0);
    uint64_t prev = c.cycles;
    int back = 0;
    for (int i = 0; i < 4000; i++) {   /* blocks of 1..7 instructions */
        SH4_TICK(&c, (uint32_t)(i % 7 + 1));
        back += c.cycles < prev;
        prev = c.cycles;
    }
    uint64_t instr = 0;
    for (int i = 0; i < 4000; i++) instr += (uint64_t)(i % 7 + 1);
    CHECK(!back);                                       /* time never goes back */
    CHECK(c.cycles - 1000 == instr / 4);               /* exactly a quarter, the fraction carried */
    CHECK(c.cpi_acc == (uint32_t)((instr % 4) * 16384));

    /* the console's cost: cpi_d 0 adds the count and leaves the fraction alone */
    c.cpi_d = 0;
    uint32_t acc = c.cpi_acc;
    uint64_t at = c.cycles;
    SH4_TICK(&c, 13);
    CHECK(c.cycles == at + 13 && c.cpi_acc == acc);

    /* ILLBLEED_CPI above 1 as before (cpi_d = cpi_x) */
    memset(&c, 0, sizeof c);
    c.cpi_x = 32768;   /* 1.5 */
    c.cpi_d = c.cpi_x;
    for (int i = 0; i < 10; i++) SH4_TICK(&c, 3);
    CHECK(c.cycles == 45 && c.cpi_acc == 0);
}

static void test_interval(void) {
    const uint32_t a[] = {2, 2, 3, 2, 3};
    CHECK(framepace_test_interval(a, 5) == 2);   /* the smallest: late frames take 3 */
    const uint32_t b[] = {3, 3, 3};
    CHECK(framepace_test_interval(b, 3) == 3);   /* a 20 fps screen */
    CHECK(framepace_test_interval(NULL, 0) == 0);   /* none seen: nothing lightened */
    const uint32_t c[] = {0, 9, 12};
    CHECK(framepace_test_interval(c, 3) == 0);   /* out of 1..8: not intervals */
    uint32_t d[20];
    d[0] = 1;   /* one 60 fps frame, then 19 at 30: the 1 has left the last 16 */
    for (int i = 1; i < 20; i++) d[i] = 2;
    CHECK(framepace_test_interval(d, 20) == 2);
}

int main(void) {
    test_cost();
    test_interval();
    printf("%s: %d failure(s)\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 1 : 0;
}
