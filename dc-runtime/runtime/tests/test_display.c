/* Display modes (display_modes.c): the mode choice, the automatic internal
 * resolution, the Alt+Enter toggle, the AA helpers and the windowed /
 * borderless / exclusive state machine, driven with fake Win32 operations
 * (no window, no display change). */
#include "display.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c)                                                              \
    do {                                                                      \
        if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } \
    } while (0)

/* a 1080p panel with DSR 1440p and 4K, 60/59/144 Hz at 1080p */
static const dm_mode k_list[] = {
    {1920, 1080, 144}, {1920, 1080, 60}, {1920, 1080, 59}, {1280, 720, 60}, {2560, 1440, 60},
    {3840, 2160, 60},  {1920, 1080, 60}, {3840, 2160, 30}, {640, 480, 60},
};
#define NLIST ((int)(sizeof k_list / sizeof k_list[0]))

/* fake operations: one monitor whose current mode set_mode changes */
typedef struct {
    dm_mode desk, cur;
    int refuse;               /* set_mode fails */
    int sets, restores, placed_kind, minimized, places;
    int rect[4];
} fake;
static int f_monitor(void *u, char *dev, int cap, dm_mode *cur, int rect[4]) {
    fake *f = (fake *)u;
    snprintf(dev, (size_t)cap, "\\\\.\\DISPLAY1");
    *cur = f->cur;
    rect[0] = rect[1] = 0;
    rect[2] = f->cur.w;
    rect[3] = f->cur.h;
    return 1;
}
static int f_desktop(void *u, const char *dev, dm_mode *out) { (void)dev; *out = ((fake *)u)->desk; return 1; }
static int f_enum(void *u, const char *dev, dm_mode *out, int cap) {
    (void)u; (void)dev;
    int n = NLIST < cap ? NLIST : cap;
    memcpy(out, k_list, (size_t)n * sizeof *out);
    return n;
}
static int f_set(void *u, const char *dev, const dm_mode *m) {
    fake *f = (fake *)u;
    (void)dev;
    if (!m) { f->cur = f->desk; f->restores++; return 1; }
    if (f->refuse) return 0;
    f->cur = *m;
    f->sets++;
    return 1;
}
static void f_place(void *u, int kind, const int rect[4]) {
    fake *f = (fake *)u;
    f->placed_kind = kind;
    f->places++;
    if (rect) memcpy(f->rect, rect, sizeof f->rect);
}
static void f_min(void *u) { ((fake *)u)->minimized++; }
static void f_log(void *u, const char *msg) { (void)u; printf("  log: %s\n", msg); }

int main(void) {
    /* parse */
    int w = -1, h = -1;
    CHECK(dm_parse_res("2560x1440", &w, &h) && w == 2560 && h == 1440);
    CHECK(dm_parse_res("desktop", &w, &h) && w == 0 && h == 0);
    CHECK(!dm_parse_res("big", &w, &h));

    /* sort / refresh choice */
    dm_mode l[16];
    memcpy(l, k_list, sizeof k_list);
    int n = dm_sort_unique(l, NLIST);
    CHECK(n == NLIST - 1);   /* the duplicate 1920x1080@60 */
    CHECK(dm_pick_refresh(l, n, 1920, 1080, 0, 144) == 59);    /* 59.94 first */
    CHECK(dm_pick_refresh(l, n, 1920, 1080, 144, 60) == 144);  /* asked for and listed */
    CHECK(dm_pick_refresh(l, n, 1920, 1080, 75, 60) == 59);    /* not listed: auto */
    CHECK(dm_pick_refresh(l, n, 3840, 2160, 0, 60) == 60);
    CHECK(dm_pick_refresh(l, n, 1600, 900, 0, 60) == 0);
    dm_mode desk = {1920, 1080, 144}, m;
    CHECK(dm_pick_mode(l, n, 3840, 2160, 0, &desk, &m) && m.w == 3840 && m.h == 2160 && m.hz == 60);
    CHECK(dm_pick_mode(l, n, 0, 0, 0, &desk, &m) && m.w == 1920 && m.hz == 59);
    CHECK(dm_pick_mode(l, n, 5120, 2880, 0, &desk, &m) && m.w == 1920 && m.h == 1080);   /* unlisted: desktop */

    /* the refresh-rate hint: even pacing of 59.94 fps only at whole multiples
     * of 59.94 / 60 Hz (within 0.5 Hz) */
    CHECK(dm_refresh_even(60000.0 / 1001.0));
    CHECK(dm_refresh_even(60.0));
    CHECK(dm_refresh_even(59.95));          /* a panel's 59.951 */
    CHECK(dm_refresh_even(119.88) && dm_refresh_even(120.0) && dm_refresh_even(240.0));
    CHECK(dm_refresh_even(179.82));
    CHECK(!dm_refresh_even(74.973));        /* the play-test's 75 Hz desktop */
    CHECK(!dm_refresh_even(75.0) && !dm_refresh_even(144.0) && !dm_refresh_even(143.856) && !dm_refresh_even(165.0));
    CHECK(!dm_refresh_even(50.0) && !dm_refresh_even(100.0) && !dm_refresh_even(30.0) && !dm_refresh_even(58.9));
    CHECK(!dm_refresh_even(0.0) && !dm_refresh_even(-60.0));
    CHECK(dm_refresh_even(dm_refresh_listed(59)) && dm_refresh_even(dm_refresh_listed(119)));
    CHECK(dm_refresh_listed(59) > 59.93 && dm_refresh_listed(59) < 59.95);
    CHECK(dm_refresh_listed(75) == 75.0 && dm_refresh_listed(144) == 144.0 && dm_refresh_listed(0) == 0.0);
    CHECK(!dm_refresh_even(dm_refresh_listed(75)));

    /* sync to display: the rate-lock decision */
    {
        const double d2 = 199494333.0 / 3334570.0;      /* D2's 263-line boot field: 59.8261 Hz */
        const double d2i = 199494333.0 / 3328330.0;     /* D2's 480i field in play: 59.9383 Hz */
        const double vga = 199494333.0 / 3328230.0;     /* Illbleed's VGA field: 59.9401 Hz */
        int k = -1;
        double r = dm_display_lock(d2, 60.0, DM_LOCK_TOL, &k);
        CHECK(k == 1 && r > 1.0029 && r < 1.0030);       /* the owner's 60.000 Hz: 0.29% fast */
        r = dm_display_lock(d2i, 60000.0 / 1001.0, DM_LOCK_TOL, &k);
        CHECK(k == 1 && r > 1.00002 && r < 1.00004);     /* a 59.94 Hz display: as good as exact */
        r = dm_display_lock(d2i, 60.0, DM_LOCK_TOL, &k);
        CHECK(k == 1 && r > 1.0010 && r < 1.0011);
        r = dm_display_lock(vga, 60.0, DM_LOCK_TOL, &k);
        CHECK(k == 1 && r > 1.0009 && r < 1.0011);
        r = dm_display_lock(vga, 60000.0 / 1001.0, DM_LOCK_TOL, &k);
        CHECK(k == 1 && fabs(r - 1.0) < 0.0001);         /* exclusive at the 59 Hz listing: as good as exact */
        r = dm_display_lock(d2, 120.0, DM_LOCK_TOL, &k);
        CHECK(k == 2 && r > 1.0029 && r < 1.0030);       /* two refreshes a field */
        CHECK(dm_display_lock(d2, 239.76, DM_LOCK_TOL, &k) > 0.0 && k == 4);
        CHECK(dm_display_lock(d2, 59.5, DM_LOCK_TOL, &k) == 0.0 && k == 0);   /* 0.54% slow: past the tolerance */
        CHECK(dm_display_lock(d2, 75.0, DM_LOCK_TOL, &k) == 0.0 && k == 0);
        CHECK(dm_display_lock(d2, 144.0, DM_LOCK_TOL, &k) == 0.0);
        CHECK(dm_display_lock(vga, 165.0, DM_LOCK_TOL, &k) == 0.0);
        CHECK(dm_display_lock(vga, 50.0, DM_LOCK_TOL, &k) == 0.0);
        CHECK(dm_display_lock(vga, 0.0, DM_LOCK_TOL, &k) == 0.0 && dm_display_lock(0.0, 60.0, DM_LOCK_TOL, &k) == 0.0);
        CHECK(dm_display_lock(vga, -60.0, DM_LOCK_TOL, &k) == 0.0);
        CHECK(dm_display_lock(vga, 60.0 * 9, DM_LOCK_TOL, &k) == 0.0);   /* k above 8 */
        CHECK(dm_display_lock(vga, 60.0, 0.0, &k) == 0.0);              /* tolerance 0: only exact */
        CHECK(dm_display_lock(vga, vga, 0.0, &k) == 1.0 && k == 1);
        /* the phase error wraps into [-period/2, period/2) */
        CHECK(fabs(dm_phase_error(10.25, 0.0, 1.0) - 0.25) < 1e-12);
        CHECK(fabs(dm_phase_error(10.75, 0.0, 1.0) + 0.25) < 1e-12);
        CHECK(fabs(dm_phase_error(-0.25, 0.0, 1.0) + 0.25) < 1e-12);
        CHECK(fabs(dm_phase_error(3.0, 3.0, 1.0)) < 1e-12 && dm_phase_error(1.0, 0.0, 0.0) == 0.0);
        double e;
        CHECK(fabs(dm_phase_correct(10.5, 0.0, 1.0, 0.25, 0.1, 1.0, &e) + 0.025) < 1e-12 && fabs(e - 0.25) < 1e-12);
        CHECK(fabs(dm_phase_correct(10.5, 0.0, 1.0, 0.25, 0.1, 0.01, NULL) + 0.01) < 1e-12);   /* capped */
    }
    /* sync to display: the compositor's measured period (dm_meas_step) is
     * kept across gaps, a period wobbling by a tick, odd and backward
     * timestamps; dropped only by a mode change or a minute without timing
     * (0.5.4 dropped it at each, and the lock flipped to "rate only" every few
     * seconds on the owner's 60.002 Hz display) */
    {
        const double f = 1e7, P = f / 60.002;   /* a true 60.002 Hz display, 10 MHz QPC */
        const int64_t t0 = 123456789;
        dm_meas m;
        memset(&m, 0, sizeof m);
        double t = 0;   /* seconds */
#define VB_AT(s) (t0 + (int64_t)(floor((s) * f / P) * P))
#define STEP(s, samp, nom) dm_meas_step(&m, (samp), (samp) ? VB_AT(s) : 0, (nom), t0 + (int64_t)((s) * f), f)
        CHECK(STEP(t, 1, 166661.0) == DM_MEAS_FIRST && m.measured == 0.0);
        int got = 0;
        for (t = 0.25; t < 2.6; t += 0.25) got |= STEP(t, 1, 166661.0) == DM_MEAS_MEASURED;
        CHECK(got && fabs(m.measured - P) < 1.0);   /* within a tick after 2 s */
        /* the compositor's period wobbles by a tick: the same clock, kept */
        for (; t < 4.0; t += 0.25) CHECK(STEP(t, 1, (int)(t * 4) & 1 ? 166662.0 : 166661.0) != DM_MEAS_MODE);
        CHECK(m.measured > 0.0);
        /* a pause / focus change: no samples for 20 s, kept (phase from the last vblank) */
        int64_t last_vb = m.vb;
        for (; t < 24.0; t += 0.25) CHECK(STEP(t, 0, 0.0) == DM_MEAS_NONE);
        CHECK(m.measured > 0.0 && m.vb == last_vb);
        CHECK(STEP(t, 1, 166661.0) == DM_MEAS_MEASURED && fabs(m.measured - P) < 0.01);
        /* odd and backward timestamps: a new span, the period kept */
        CHECK(dm_meas_step(&m, 1, VB_AT(t + 0.25) + (int64_t)(P / 2), 166661.0, t0 + (int64_t)((t + 0.25) * f), f) ==
              DM_MEAS_ODD && m.measured > 0.0);
        CHECK(dm_meas_step(&m, 1, VB_AT(t - 5.0), 166661.0, t0 + (int64_t)((t + 0.5) * f), f) == DM_MEAS_BACK &&
              m.measured > 0.0);
        /* a 30-minute span: still whole periods with the measured period (the
         * rounded nominal one would be 0.3 of a period off by then) */
        memset(&m, 0, sizeof m);
        STEP(0.0, 1, 166661.0);
        STEP(2.5, 1, 166661.0);
        CHECK(STEP(1800.0, 1, 166661.0) == DM_MEAS_MEASURED && fabs(m.measured - P) < 0.001);
        /* a mode change (59.94 Hz): dropped, measured again */
        t = 1800.0;
        CHECK(dm_meas_step(&m, 1, VB_AT(t + 0.25), f / (60000.0 / 1001.0), t0 + (int64_t)((t + 0.25) * f), f) ==
                  DM_MEAS_MODE && m.measured == 0.0);
        /* a minute without timing: dropped */
        memset(&m, 0, sizeof m);
        STEP(0.0, 1, 166661.0);
        STEP(2.5, 1, 166661.0);
        CHECK(m.measured > 0.0);
        CHECK(STEP(50.0, 0, 0.0) == DM_MEAS_NONE && m.measured > 0.0);
        CHECK(STEP(63.0, 0, 0.0) == DM_MEAS_EXPIRED && m.measured == 0.0);
#undef STEP
#undef VB_AT
    }
    /* sync to display: the clock source.  The compositor's vblanks are the
     * PRIMARY display's: phase (and the measured rate) only for a window on
     * the primary monitor, not exclusive fullscreen, with the rate measured
     * and near the monitor's; else the rate alone (no phase nudge) */
    {
        const double ntsc = 60000.0 / 1001.0;
        CHECK(dm_clock_source(60.0, 1, 0, 60.0002, DM_LOCK_TOL) == DM_CLOCK_PHASE);
        CHECK(dm_clock_source(60.0, 1, 0, ntsc, DM_LOCK_TOL) == DM_CLOCK_PHASE);   /* a 59.94 Hz mode reported as 60 */
        /* the window on a secondary monitor: the compositor's clock (the
         * primary's) is never used, even when its rate happens to match */
        CHECK(dm_clock_source(60.0, 0, 0, 60.0, DM_LOCK_TOL) == DM_CLOCK_RATE_SECONDARY);
        CHECK(dm_clock_source(ntsc, 0, 0, 0.0, DM_LOCK_TOL) == DM_CLOCK_RATE_SECONDARY);
        CHECK(dm_clock_source(60.0, 0, 0, 144.0, DM_LOCK_TOL) == DM_CLOCK_RATE_SECONDARY);
        /* exclusive fullscreen bypasses the compositor, primary or not */
        CHECK(dm_clock_source(60.0, 1, 1, 60.0, DM_LOCK_TOL) == DM_CLOCK_RATE_EXCLUSIVE);
        CHECK(dm_clock_source(60.0, 0, 1, 60.0, DM_LOCK_TOL) == DM_CLOCK_RATE_EXCLUSIVE);
        /* primary, not measured yet (the first 2 s) or another rate */
        CHECK(dm_clock_source(60.0, 1, 0, 0.0, DM_LOCK_TOL) == DM_CLOCK_RATE_UNMEASURED);
        CHECK(dm_clock_source(60.0, 1, 0, 75.0, DM_LOCK_TOL) == DM_CLOCK_RATE_MISMATCH);
        /* no window / unknown rate */
        CHECK(dm_clock_source(0.0, 1, 0, 60.0, DM_LOCK_TOL) == DM_CLOCK_NONE);
        CHECK(dm_clock_source(-1.0, 0, 1, 0.0, DM_LOCK_TOL) == DM_CLOCK_NONE);
        /* the log's words */
        CHECK(strcmp(dm_clock_source_text(DM_CLOCK_PHASE), "phase-locked to the primary display") == 0);
        CHECK(strcmp(dm_clock_source_text(DM_CLOCK_RATE_SECONDARY), "rate only: the window is on a secondary monitor") == 0);
        CHECK(strncmp(dm_clock_source_text(DM_CLOCK_RATE_EXCLUSIVE), "rate only", 9) == 0);
        CHECK(strncmp(dm_clock_source_text(DM_CLOCK_RATE_UNMEASURED), "rate only", 9) == 0);
        CHECK(strncmp(dm_clock_source_text(DM_CLOCK_RATE_MISMATCH), "rate only", 9) == 0);
    }
    /* sync to display: the cadence a 60 Hz mailbox display shows.  A model of
     * spg.c's pacing (absolute schedule; work then a wait) for 30 fps content
     * (a new picture every second field, its hand-over at the end of the
     * field's work: 3 / 8 ms alternately plus 0-4 ms of jitter), shown by a
     * display that at each vblank latches the newest hand-over at least 1 ms
     * old.  Every picture should be shown for exactly 2 refreshes. */
    {
        /* D2: 263 lines at boot, 480i (525 lines, 59.938 Hz) in play; Illbleed: VGA */
        const double rates[2] = {199494333.0 / 3334570.0, 199494333.0 / 3328330.0};
        for (int g = 0; g < 2; g++)
            for (int lock = 0; lock < 2; lock++) {
                const double pd = 1.0 / 60.0, vb0 = 0.0031, lat = 0.001, secs = 60.0;
                int k = 0;
                double ratio = lock ? dm_display_lock(rates[g], 60.0, DM_LOCK_TOL, &k) : 0.0;
                double field = ratio > 0.0 ? 1.0 / (rates[g] * ratio) : 1.0 / rates[g];
                int nf = (int)(secs / field) + 4;
                double *hand = (double *)malloc(sizeof(double) * (size_t)nf);
                double due = 0.0, wake = 0.0;
                uint32_t lcg = 12345u;
                for (int f = 0; f < nf; f++) {
                    lcg = lcg * 1664525u + 1013904223u;
                    double work = ((f & 1) ? 0.008 : 0.003) + (double)(lcg >> 8) / 16777216.0 * 0.004;
                    hand[f] = wake + work;
                    due += field;
                    if (ratio > 0.0) due += dm_phase_correct(due, vb0, pd, 0.001, 0.1, 0.0002, NULL);
                    wake = due > hand[f] ? due : hand[f];
                }
                /* the run length of each picture over the display's refreshes, from 2 s on */
                int f = 0, last_pic = -1, run = 0, uneven = 0, runs = 0, first_done = 0;
                for (int n = (int)(2.0 / pd); n * pd + vb0 < secs; n++) {
                    double t = n * pd + vb0;
                    while (f + 1 < nf && hand[f + 1] + lat <= t) f++;
                    int pic = f / 2;
                    if (pic == last_pic) { run++; continue; }
                    if (last_pic >= 0 && run && first_done) { runs++; if (run != 2) uneven++; }
                    if (last_pic >= 0) first_done = 1;   /* the first run began before the 2 s: cut */
                    last_pic = pic;
                    run = 1;
                }
                free(hand);
                printf("cadence %s at 60 Hz, %s: %d of %d pictures not shown for 2 refreshes\n", g ? "59.938 Hz (D2 480i)" : "59.826 Hz (D2 boot)",
                       lock ? "sync to display" : "own rate", uneven, runs);
                if (lock) CHECK(k == 1 && uneven == 0 && runs > 1500);
                else CHECK(uneven > (g ? 3 : 10));   /* the judder the lock removes: one stretch per beat */
            }
    }

    /* automatic internal resolution: 4:3 and 16:9 (wide 4/3) */
    const float w169 = (16.f / 9.f) / (4.f / 3.f);
    CHECK(dm_auto_scale(1920, 1080, 1.f, 8) == 3);
    CHECK(dm_auto_scale(2560, 1440, 1.f, 8) == 3);
    CHECK(dm_auto_scale(3840, 2160, 1.f, 8) == 5);
    CHECK(dm_auto_scale(1920, 1080, w169, 8) == 3);
    CHECK(dm_auto_scale(3840, 2160, w169, 8) == 5);
    CHECK(dm_auto_scale(1280, 960, 1.f, 8) == 2);
    CHECK(dm_auto_scale(640, 480, 1.f, 8) == 1);
    CHECK(dm_auto_scale(7680, 4320, 1.f, 8) == 8);   /* 9 would be needed: clamped */
    CHECK(dm_auto_scale(0, 0, 1.f, 8) == 1);
    CHECK(dm_auto_scale(1920, 1200, 1.f, 8) == 3);   /* 16:10, 4:3 picture: 1200 lines */

    /* integer scaling: the largest whole multiple that fits */
    CHECK(dm_integer_scale(1920, 1080, 1.f, 8) == 2);
    CHECK(dm_integer_scale(2560, 1440, 1.f, 8) == 3);
    CHECK(dm_integer_scale(3840, 2160, 1.f, 8) == 4);
    CHECK(dm_integer_scale(1920, 1080, w169, 8) == 2);   /* 1706x960 */
    CHECK(dm_integer_scale(1280, 960, 1.f, 8) == 2);
    CHECK(dm_integer_scale(1279, 960, 1.f, 8) == 1);
    CHECK(dm_integer_scale(600, 400, 1.f, 8) == 1);
    CHECK(dm_integer_scale(7680, 4320, 1.f, 8) == 8);
    {
        int x, y, w, h;
        dm_present_rect(1920, 1080, 4.f / 3.f, 0, &x, &y, &w, &h);   /* fill: 1440x1080 */
        CHECK(x == 240 && y == 0 && w == 1440 && h == 1080);
        dm_present_rect(1920, 1080, 4.f / 3.f, 1, &x, &y, &w, &h);   /* integer: 1280x960 */
        CHECK(x == 320 && y == 60 && w == 1280 && h == 960);
        dm_present_rect(3840, 2160, 4.f / 3.f, 1, &x, &y, &w, &h);   /* 2560x1920 */
        CHECK(x == 640 && y == 120 && w == 2560 && h == 1920);
        dm_present_rect(1920, 1080, 16.f / 9.f, 1, &x, &y, &w, &h);  /* 16:9 picture, 2x: 1707x960 */
        CHECK(w == 1707 && h == 960 && y == 60);
        dm_present_rect(600, 400, 4.f / 3.f, 1, &x, &y, &w, &h);     /* below 1x: as large as fits */
        CHECK(w == 533 && h == 400);
        dm_present_rect(1280, 960, 4.f / 3.f, 1, &x, &y, &w, &h);    /* exact 2x: the whole output */
        CHECK(x == 0 && y == 0 && w == 1280 && h == 960);
    }

    /* aspect Auto: the output's aspect, the menu's exact values for the
     * standard ratios (the same float expressions as settings.c), clamped
     * to 4:3 .. 32:9 */
    const float w1610 = (16.f / 10.f) / (4.f / 3.f), w219 = (21.f / 9.f) / (4.f / 3.f), w329 = (32.f / 9.f) / (4.f / 3.f);
    CHECK(dm_auto_wide(1920, 1080) == w169);    /* 16:9: exactly the 16:9 choice */
    CHECK(dm_auto_wide(3840, 2160) == w169);
    CHECK(dm_auto_wide(1366, 768) == w169);     /* 1.7786: rounding of 16:9 */
    CHECK(dm_auto_wide(1600, 900) == w169);
    CHECK(dm_auto_wide(1920, 1200) == w1610);
    CHECK(dm_auto_wide(1680, 1050) == w1610);
    CHECK(dm_auto_wide(1024, 768) == 1.f);      /* 4:3 */
    CHECK(dm_auto_wide(1280, 1024) == 1.f);     /* 5:4: narrower, 4:3 */
    CHECK(dm_auto_wide(1080, 1920) == 1.f);     /* portrait */
    CHECK(dm_auto_wide(2520, 1080) == w219);    /* 21:9 exactly */
    CHECK(dm_auto_wide(5120, 1440) == w329);    /* 32:9 */
    CHECK(dm_auto_wide(3840, 1080) == w329);
    CHECK(dm_auto_wide(7680, 1080) == w329);    /* wider than 32:9: clamped */
    {   /* 3440x1440 (2.3889) and 2560x1080 (2.3704) are not 21:9 (2.3333): their own */
        float a = dm_auto_wide(3440, 1440) * (4.f / 3.f), b = dm_auto_wide(2560, 1080) * (4.f / 3.f);
        CHECK(a > 2.3885f && a < 2.3892f);
        CHECK(b > 2.3700f && b < 2.3707f);
    }
    {   /* a window dragged to an odd shape: its own aspect, inside the range */
        float c = dm_auto_wide(1500, 700) * (4.f / 3.f);
        CHECK(c > 2.1427f && c < 2.1431f);
    }
    CHECK(dm_auto_wide(0, 0) == 0.f && dm_auto_wide(1920, 0) == 0.f && dm_auto_wide(-5, 100) == 0.f);   /* unknown */
    CHECK(dm_auto_scale(5120, 1440, w329, 8) == 3);   /* 32:9 1440p: 3x is 5120x1440 */
    CHECK(dm_auto_scale(3440, 1440, dm_auto_wide(3440, 1440), 8) == 3);

    /* Alt+Enter */
    int last = DM_EXCLUSIVE;
    CHECK(dm_toggle(DM_WINDOWED, &last) == DM_EXCLUSIVE);
    CHECK(dm_toggle(DM_BORDERLESS, &last) == DM_WINDOWED && last == DM_BORDERLESS);
    CHECK(dm_toggle(DM_WINDOWED, &last) == DM_BORDERLESS);

    /* AA */
    CHECK(dm_aa_samples(AA_MSAA4) == 4 && dm_aa_samples(AA_SSAA2) == 1 && dm_aa_ssaa(AA_SSAA2) == 2);
    CHECK(dm_clamp_samples(8, 2 | 4) == 4);
    CHECK(dm_clamp_samples(4, 0) == 1);
    CHECK(dm_clamp_samples(2, 2 | 4 | 8) == 2);

    /* full-screen exclusive for the swapchain (VK_EXT_full_screen_exclusive):
     * never in windowed / borderless (a focus change cost 25-60 ms), the
     * driver's choice in exclusive mode; ILLBLEED_VK_FSE overrides */
    CHECK(dm_fse_disallow(DM_WINDOWED, NULL) == 1);
    CHECK(dm_fse_disallow(DM_BORDERLESS, NULL) == 1);
    CHECK(dm_fse_disallow(DM_EXCLUSIVE, NULL) == 0);
    CHECK(dm_fse_disallow(DM_BORDERLESS, "") == 1);
    CHECK(dm_fse_disallow(DM_BORDERLESS, "driver") == 0);
    CHECK(dm_fse_disallow(DM_EXCLUSIVE, "driver") == 0);
    CHECK(dm_fse_disallow(DM_EXCLUSIVE, "disallow") == 1);
    CHECK(dm_fse_disallow(DM_BORDERLESS, "disallow") == 1);

    /* state machine */
    fake f;
    memset(&f, 0, sizeof f);
    f.desk = f.cur = (dm_mode){1920, 1080, 144};
    dm_ops o = {&f, f_monitor, f_desktop, f_enum, f_set, f_place, f_min, f_log};
    dm_state s;
    memset(&s, 0, sizeof s);
    CHECK(dm_apply(&s, &o, DM_BORDERLESS, 0, 0, 0) == DM_BORDERLESS && f.placed_kind == DM_BORDERLESS && !f.sets);
    CHECK(f.rect[2] == 1920 && f.rect[3] == 1080);
    /* exclusive 4K (DSR) */
    CHECK(dm_apply(&s, &o, DM_EXCLUSIVE, 3840, 2160, 0) == DM_EXCLUSIVE);
    CHECK(f.sets == 1 && f.cur.w == 3840 && f.cur.hz == 60 && s.changed && f.rect[2] == 3840);
    /* alt-tab: desktop back and minimised; back: 4K again */
    dm_activate(&s, &o, 0);
    CHECK(f.restores == 1 && f.cur.w == 1920 && f.minimized == 1 && s.suspended && !s.changed);
    dm_activate(&s, &o, 1);
    CHECK(f.sets == 2 && f.cur.w == 3840 && s.changed && f.placed_kind == DM_EXCLUSIVE);
    /* v0.7.2 playtest: the Settings menu opened in exclusive mode at 2560x1440
     * and the desktop mode came back.  A focus change inside this process (the
     * overlay, a driver or IME window of ours) must not leave exclusive mode */
    {
        int r = f.restores, mn = f.minimized, st = f.sets;
        CHECK(!dm_focus_lost(&s, &o, 0, "illbleed.exe (overlay)", 1000.0));
        CHECK(!s.pending && !s.suspended && s.changed && f.cur.w == 3840);
        CHECK(!dm_tick(&s, &o, 1, 1500.0));
        CHECK(f.restores == r && f.minimized == mn && f.sets == st);
        /* another program for a moment (a notification, the Game Bar): back
         * before the delay, no mode change */
        CHECK(dm_focus_lost(&s, &o, 1, "popup.exe", 2000.0) && s.pending);
        CHECK(!dm_tick(&s, &o, 0, 2000.0 + DM_DEACTIVATE_DELAY_MS / 2));
        CHECK(!dm_tick(&s, &o, 1, 2000.0 + DM_DEACTIVATE_DELAY_MS - 1));
        CHECK(!s.pending && !s.suspended && f.restores == r && f.minimized == mn);
        /* WM_ACTIVATEAPP TRUE before the delay also cancels it */
        CHECK(dm_focus_lost(&s, &o, 1, "popup.exe", 3000.0));
        dm_activate(&s, &o, 1);
        CHECK(!s.pending && !dm_tick(&s, &o, 0, 9000.0) && f.restores == r && f.sets == st);
        /* a real alt-tab: another program keeps the focus past the delay */
        CHECK(dm_focus_lost(&s, &o, 1, "notepad.exe", 4000.0));
        CHECK(!dm_tick(&s, &o, 0, 4100.0));
        CHECK(dm_tick(&s, &o, 0, 4000.0 + DM_DEACTIVATE_DELAY_MS));
        CHECK(s.suspended && f.restores == r + 1 && f.minimized == mn + 1 && f.cur.w == 1920);
        CHECK(!dm_focus_lost(&s, &o, 1, "notepad.exe", 4500.0));   /* already out */
        dm_activate(&s, &o, 1);
        CHECK(!s.suspended && f.sets == st + 1 && f.cur.w == 3840);
        /* not exclusive: focus changes are ignored */
        dm_state b;
        memset(&b, 0, sizeof b);
        b.cur = DM_BORDERLESS;
        CHECK(!dm_focus_lost(&b, &o, 1, "notepad.exe", 0.0) && !b.pending);
    }
    /* exit */
    int r_exit = f.restores;
    dm_restore(&s, &o);
    CHECK(f.restores == r_exit + 1 && f.cur.w == 1920 && !s.changed);
    dm_restore(&s, &o);
    CHECK(f.restores == r_exit + 1);   /* nothing to undo */
    /* exclusive at the desktop resolution, auto refresh: 59 Hz, a change */
    CHECK(dm_apply(&s, &o, DM_EXCLUSIVE, 0, 0, 0) == DM_EXCLUSIVE && f.cur.hz == 59 && s.changed);
    /* windowed: desktop back */
    CHECK(dm_apply(&s, &o, DM_WINDOWED, 0, 0, 0) == DM_WINDOWED && f.cur.hz == 144 && f.placed_kind == DM_WINDOWED);
    /* the desktop mode already: no change, nothing to restore */
    int r0 = f.restores;
    CHECK(dm_apply(&s, &o, DM_EXCLUSIVE, 1920, 1080, 144) == DM_EXCLUSIVE && !s.changed);
    CHECK(dm_apply(&s, &o, DM_WINDOWED, 0, 0, 0) == DM_WINDOWED && f.restores == r0);
    /* the driver refuses: borderless */
    f.refuse = 1;
    CHECK(dm_apply(&s, &o, DM_EXCLUSIVE, 2560, 1440, 0) == DM_BORDERLESS && f.placed_kind == DM_BORDERLESS && !s.changed);
    f.refuse = 0;

    /* v0.7.4 playtest (BUG A): Enhanced picked while already borderless at
     * 1920x1080 re-placed the window over itself and the screen went black
     * until alt-tab.  Re-applying what is in effect must touch nothing */
    {
        dm_state t;
        memset(&t, 0, sizeof t);
        f.cur = f.desk;
        CHECK(dm_apply(&t, &o, DM_WINDOWED, 0, 0, 0) == DM_WINDOWED && t.unchanged);   /* start-up: windowed already */
        int p0 = f.places;
        CHECK(dm_apply(&t, &o, DM_BORDERLESS, 0, 0, 0) == DM_BORDERLESS && !t.unchanged && f.places == p0 + 1);
        CHECK(dm_apply(&t, &o, DM_BORDERLESS, 0, 0, 0) == DM_BORDERLESS && t.unchanged && f.places == p0 + 1);
        CHECK(dm_apply(&t, &o, DM_BORDERLESS, 2560, 1440, 144) == DM_BORDERLESS && t.unchanged && f.places == p0 + 1);
        /* the desktop resolution changed behind us: placed again */
        f.cur = (dm_mode){2560, 1440, 60};
        CHECK(dm_apply(&t, &o, DM_BORDERLESS, 0, 0, 0) == DM_BORDERLESS && !t.unchanged && f.places == p0 + 2 &&
              f.rect[2] == 2560);
        f.cur = f.desk;
        CHECK(dm_apply(&t, &o, DM_BORDERLESS, 0, 0, 0) == DM_BORDERLESS && !t.unchanged && f.rect[2] == 1920);
        /* exclusive: the same mode again does nothing; another one is set */
        int s0 = f.sets, p1 = f.places;
        CHECK(dm_apply(&t, &o, DM_EXCLUSIVE, 3840, 2160, 0) == DM_EXCLUSIVE && f.sets == s0 + 1 && f.places == p1 + 1);
        CHECK(dm_apply(&t, &o, DM_EXCLUSIVE, 3840, 2160, 0) == DM_EXCLUSIVE && t.unchanged && f.sets == s0 + 1 &&
              f.places == p1 + 1);
        CHECK(dm_apply(&t, &o, DM_EXCLUSIVE, 3840, 2160, 60) == DM_EXCLUSIVE && t.unchanged);   /* 60 is what auto picked */
        CHECK(dm_apply(&t, &o, DM_EXCLUSIVE, 2560, 1440, 0) == DM_EXCLUSIVE && !t.unchanged && f.sets == s0 + 2 &&
              f.cur.w == 2560);
        /* suspended (alt-tabbed away): applying exclusive is a real apply */
        dm_activate(&t, &o, 0);
        CHECK(t.suspended);
        CHECK(dm_apply(&t, &o, DM_EXCLUSIVE, 2560, 1440, 0) == DM_EXCLUSIVE && !t.unchanged && !t.suspended &&
              f.cur.w == 2560);
        /* exclusive -> borderless -> borderless */
        int r1 = f.restores;
        CHECK(dm_apply(&t, &o, DM_BORDERLESS, 0, 0, 0) == DM_BORDERLESS && !t.unchanged && f.restores == r1 + 1 &&
              f.rect[2] == 1920);
        CHECK(dm_apply(&t, &o, DM_BORDERLESS, 0, 0, 0) == DM_BORDERLESS && t.unchanged);
        /* the exclusive desktop mode itself (no change) twice */
        CHECK(dm_apply(&t, &o, DM_EXCLUSIVE, 1920, 1080, 144) == DM_EXCLUSIVE && !t.unchanged && !t.changed);
        CHECK(dm_apply(&t, &o, DM_EXCLUSIVE, 1920, 1080, 144) == DM_EXCLUSIVE && t.unchanged);
        CHECK(dm_apply(&t, &o, DM_WINDOWED, 0, 0, 0) == DM_WINDOWED && !t.unchanged && f.placed_kind == DM_WINDOWED);
        CHECK(dm_apply(&t, &o, DM_WINDOWED, 0, 0, 0) == DM_WINDOWED && t.unchanged);
    }

    /* after a state load: hold the last GPU picture (dm_hold, pvr_display.c) */
    {
        dm_hold h;
        int e;
        /* two native vblanks, then the GPU picture (slot 1): the last one (slot 2) held twice */
        dm_hold_start(&h, 1, 20);
        CHECK(dm_hold_slot(&h, -1, 2, &e) == 2 && e == 0);
        CHECK(dm_hold_slot(&h, -1, 2, &e) == 2 && e == 0);
        CHECK(dm_hold_slot(&h, 1, 2, &e) == 1 && e == 1 && h.held == 2);
        CHECK(dm_hold_slot(&h, -1, 1, &e) == -1 && e == 0);   /* over: the native picture again */
        /* the cap: held 3 vblanks, then the native picture */
        dm_hold_start(&h, 1, 3);
        CHECK(dm_hold_slot(&h, -1, 0, &e) == 0 && e == 0);
        CHECK(dm_hold_slot(&h, -1, 0, &e) == 0 && e == 0);
        CHECK(dm_hold_slot(&h, -1, 0, &e) == 0 && e == 2 && h.held == 3);
        CHECK(dm_hold_slot(&h, -1, 0, &e) == -1 && e == 0);
        /* no GPU picture before the load (a movie, the boot): never held */
        dm_hold_start(&h, 0, 20);
        CHECK(dm_hold_slot(&h, -1, 0, &e) == -1 && e == 0);
        /* nothing presentable to hold: ends at once */
        dm_hold_start(&h, 1, 20);
        CHECK(dm_hold_slot(&h, -1, -1, &e) == -1 && e == 2 && h.held == 0);
        /* the GPU picture at the first vblank: no hold */
        dm_hold_start(&h, 1, 20);
        CHECK(dm_hold_slot(&h, 3, 2, &e) == 3 && e == 1 && h.held == 0);
    }

    if (fails) { fprintf(stderr, "test_display: %d failure(s)\n", fails); return 1; }
    printf("test_display: OK\n");
    return 0;
}
