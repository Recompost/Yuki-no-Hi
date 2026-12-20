/* Watchdog: a game that has stopped for good (watchdog.h). */
#include "watchdog.h"
#include "gamedesc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>   /* SetThreadStackGuarantee: the crash test's line */
#endif

#define SR_BL 0x10000000u

static int g_enabled = -1;
static char g_why[256];
static uint32_t g_bl_run;                   /* vblanks in a row with SR.BL set */
static uint64_t g_vblank;                   /* the last vblank seen */
static uint64_t g_sys_win_start, g_sys_in_win, g_sys_total;
static uint32_t g_sys_last, g_sys_last_pr;
static uint64_t g_last_renders, g_last_render_vb, g_longest_gap, g_logged_gap;
static uint64_t g_norender_limit;           /* vblanks */

static void init(void) {
    const char *e = getenv("ILLBLEED_WATCHDOG");
    if (e && *e) g_enabled = e[0] != '0';
    else g_enabled = !game_ops()->hw.released_model;   /* on, but in STILLBLEED as released */
    double s = WD_NORENDER_S;
    const char *r = getenv("ILLBLEED_WATCHDOG_RENDER_S");
    if (r && *r && atof(r) > 0) s = atof(r);
    g_norender_limit = (uint64_t)(s * 59.94 + 0.5);
}

int watchdog_enabled(void) {
    if (g_enabled < 0) init();
    return g_enabled;
}

void watchdog_reset(int enabled) {
    g_enabled = -1;
    init();
    if (enabled >= 0) g_enabled = enabled;
    g_why[0] = 0;
    g_bl_run = 0;
    g_vblank = 0;
    g_sys_win_start = g_sys_in_win = g_sys_total = 0;
    g_last_renders = g_last_render_vb = g_longest_gap = g_logged_gap = 0;
}

const char *watchdog_reason(void) { return g_why; }
void watchdog_set_reason(const char *why) { snprintf(g_why, sizeof g_why, "%s", why ? why : "unknown"); }
uint64_t watchdog_longest_gap(void) { return g_longest_gap; }

void watchdog_unknown_syscall(uint32_t target, uint32_t pr) {
    if (!watchdog_enabled()) return;
    if (g_vblank - g_sys_win_start >= WD_SYSCALL_WINDOW) {   /* a new window */
        g_sys_win_start = g_vblank;
        g_sys_in_win = 0;
    }
    g_sys_in_win++;
    g_sys_total++;
    g_sys_last = target;
    g_sys_last_pr = pr;
}

static int wd_dead(char *why, size_t cap) {
    if (why && cap) snprintf(why, cap, "%s", g_why);
    fprintf(stderr, "[watchdog] the game stopped responding at vblank %llu: %s\n", (unsigned long long)g_vblank, g_why);
    return 1;
}

/* ILLBLEED_WATCHDOG_TEST_AT=<vblank>[,fiber] (tests: the F9 recovery,
 * pvr_display.c stopped_loop): a stop declared once, at the first vblank from
 * that one (",fiber": the first one that runs on a host fiber other than the
 * main one, savestate.h) */
extern int sh4rt_fiber_idx;
static int test_stop(uint64_t vblank) {
    static int parsed, done, want_fiber;
    static uint64_t at;
    if (!parsed) {
        parsed = 1;
        const char *e = getenv("ILLBLEED_WATCHDOG_TEST_AT");
        if (e && *e) {
            at = strtoull(e, NULL, 10);
            want_fiber = strstr(e, "fiber") != NULL;
        }
    }
    if (done || !at || vblank < at || (want_fiber && sh4rt_fiber_idx == 0)) return 0;
    done = 1;
    snprintf(g_why, sizeof g_why, "a test stop (ILLBLEED_WATCHDOG_TEST_AT) on host fiber %d", sh4rt_fiber_idx);
    return 1;
}

/* ILLBLEED_TEST_CRASH_KIND=stack (or overflow): a stack overflow (endless
 * recursion, 4 KB a call) in place of the access violation */
#if defined(_MSC_VER) || defined(__clang__)
__declspec(noinline)
#endif
static int test_recurse(volatile char *prev, unsigned depth) {
    volatile char buf[4096];
    buf[0] = prev ? prev[0] + 1 : 1;
    buf[sizeof buf - 1] = buf[0];
    if (depth > (1u << 30)) return 0;   /* never: a 4 TB stack */
    return test_recurse(buf, depth + 1) + buf[sizeof buf - 1];
}

/* ILLBLEED_TEST_CRASH_AT=<vblank>: an access violation there (tests the
 * crash report, logfile.c: the [crash] line and the minidump);
 * ILLBLEED_TEST_CRASH_KIND=overflow_fiber: the stack overflow at the first
 * vblank from then on that runs on one of the game's host fibers (fiber.c;
 * their stack guarantee is set per fiber).  The test's line gives the host
 * fiber and the stack guarantee there (read with SetThreadStackGuarantee(0)) */
static void test_crash(uint64_t vblank) {
    static int64_t at = -2;
    if (at == -2) {
        const char *e = getenv("ILLBLEED_TEST_CRASH_AT");
        at = e && *e ? (int64_t)strtoull(e, NULL, 10) : -1;
    }
    if (at < 0 || vblank < (uint64_t)at) return;
    const char *kind = getenv("ILLBLEED_TEST_CRASH_KIND");
    int on_fiber = kind && !strcmp(kind, "overflow_fiber");
    if (on_fiber && sh4rt_fiber_idx == 0) return;   /* wait for a game fiber */
    unsigned long guarantee = 0;
#ifdef _WIN32
    {
        ULONG g = 0;   /* 0: read this thread's or fiber's guarantee, unchanged */
        if (SetThreadStackGuarantee(&g)) guarantee = g;
    }
#endif
    fprintf(stderr, "[watchdog] test: a crash at vblank %llu on host fiber %d, stack guarantee %lu "
            "(ILLBLEED_TEST_CRASH_AT)\n", (unsigned long long)vblank, sh4rt_fiber_idx, guarantee);
    if (kind && (!strcmp(kind, "stack") || !strcmp(kind, "overflow") || on_fiber)) {   /* "overflow": STILLBLEED's name */
        volatile int r = test_recurse(NULL, 0);
        (void)r;
    }
    *(volatile int *)(uintptr_t)16 = 1;
}

int watchdog_vblank(uint32_t sr, uint64_t vblank, uint64_t renders, char *why, size_t cap) {
    test_crash(vblank);
    if (!watchdog_enabled() || g_why[0]) return 0;
    if (test_stop(vblank)) {
        g_vblank = vblank;
        return wd_dead(why, cap);
    }
    if (vblank < g_vblank) {   /* a state loaded from earlier: start counting again */
        g_bl_run = 0;
        g_sys_win_start = vblank;
        g_sys_in_win = 0;
        g_last_renders = renders;
        g_last_render_vb = vblank;
    }
    g_vblank = vblank;
    /* SR.BL held: no interrupt is ever taken again */
    g_bl_run = (sr & SR_BL) ? g_bl_run + 1 : 0;
    if (g_bl_run >= WD_BL_VBLANKS) {
        snprintf(g_why, sizeof g_why, "SR.BL (exceptions and interrupts blocked) has been set for %u vblanks (SR=0x%08X)",
                 g_bl_run, sr);
        return wd_dead(why, cap);
    }
    /* calls to no code */
    if (g_sys_in_win >= WD_SYSCALL_STORM && vblank - g_sys_win_start < WD_SYSCALL_WINDOW) {
        snprintf(g_why, sizeof g_why, "%llu calls to addresses with no code within %llu vblanks (the last to 0x%08X "
                 "from pr=0x%08X; %llu in all)", (unsigned long long)g_sys_in_win,
                 (unsigned long long)(vblank - g_sys_win_start + 1), g_sys_last, g_sys_last_pr,
                 (unsigned long long)g_sys_total);
        return wd_dead(why, cap);
    }
    /* renders */
    if (renders != g_last_renders || g_last_render_vb == 0) {
        g_last_renders = renders;
        g_last_render_vb = vblank;
    }
    uint64_t gap = vblank - g_last_render_vb;
    if (gap > g_longest_gap) g_longest_gap = gap;
    if (gap >= 180 && gap >= g_logged_gap + 180) {   /* every 3 s of a long gap: the limit's margin, in the log */
        g_logged_gap = gap;
        fprintf(stderr, "[watchdog] no render for %.0f s (vblank %llu)\n", gap / 59.94, (unsigned long long)vblank);
    }
    if (gap == 0) g_logged_gap = 0;
    if (gap >= g_norender_limit) {
        snprintf(g_why, sizeof g_why, "no render for %llu vblanks (%.0f s) while the vblanks went on",
                 (unsigned long long)gap, gap / 59.94);
        return wd_dead(why, cap);
    }
    return 0;
}
