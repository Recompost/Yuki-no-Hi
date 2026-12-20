/* Which translated functions ran (ILLBLEED_COVERAGE=<file>; coverage.h).
 *
 * Every translated function's entry stores 1 into its byte of sh4_cov_map
 * (recomp.py: SH4_COV(i), in sh4_func_addrs order; one store, no branch, so
 * it is always on).  With ILLBLEED_COVERAGE set, the map is written at exit:
 *
 *   # sh4rt coverage: <game> functions <n> ran <k>
 *   0x8C010000 1
 *   0x8C0100A4 0
 *   ...
 *
 * one line per translated function (HLE entries included: their stubs run
 * too).  tools/coverage_merge.py merges the files of several runs (the union,
 * what never ran, what one set of runs reached that another did not).  Code
 * that ran without a translation is listed by the interpreter instead
 * (interp_entries.txt, "[interp] no translated function"). */
#include "coverage.h"
#include "sh4.h"
#include "game.h"

#include <stdio.h>
#include <stdlib.h>

extern const uint32_t sh4_func_count;
extern const uint32_t sh4_func_addrs[];
extern uint8_t sh4_cov_map[];

static const char *g_cov_path;

static void coverage_write_map(void) {
    if (!g_cov_path) return;
    FILE *f = fopen(g_cov_path, "w");
    if (!f) {
        fprintf(stderr, "[coverage] cannot write %s\n", g_cov_path);
        return;
    }
    uint32_t ran = 0;
    for (uint32_t i = 0; i < sh4_func_count; i++) ran += sh4_cov_map[i] != 0;
    fprintf(f, "# sh4rt coverage: %s functions %u ran %u\n", sh4rt_game_name(), sh4_func_count, ran);
    for (uint32_t i = 0; i < sh4_func_count; i++) fprintf(f, "0x%08X %d\n", sh4_func_addrs[i], sh4_cov_map[i] != 0);
    fclose(f);
    fprintf(stderr, "[coverage] %u of %u translated functions ran: %s\n", ran, sh4_func_count, g_cov_path);
}

void sh4rt_coverage_init(void) {
    const char *e = getenv("ILLBLEED_COVERAGE");
    if (!e || !*e || (e[0] == '0' && !e[1])) return;
    g_cov_path = e;
    atexit(coverage_write_map);
    fprintf(stderr, "[coverage] the functions that run are written to %s at exit\n", e);
}

uint32_t sh4rt_coverage_ran(void) {
    uint32_t ran = 0;
    for (uint32_t i = 0; i < sh4_func_count; i++) ran += sh4_cov_map[i] != 0;
    return ran;
}
