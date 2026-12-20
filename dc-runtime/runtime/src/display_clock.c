/* The display clock for sync to display (display.h dclock_*, spg.c pacing).
 *
 * A background thread samples, every DC_PERIOD_MS:
 *   - the monitor the window is on (display_window_monitor: its refresh as
 *     QueryDisplayConfig's exact rational, e.g. 60.000 or 59.940, 0 without
 *     a window; whether it is the primary monitor; exclusive fullscreen);
 *   - the compositor's timing (DwmGetCompositionTimingInfo: a vblank time and
 *     the refresh period in QPC ticks).  The period it gives is rounded to
 *     100 ns units (60 Hz: 166666 -> 60.00024 Hz), so the thread measures it
 *     from two vblank times at least DC_SPAN_S apart; the vblank time itself
 *     is exact.  On Windows 8.1+ the compositor's clock is the PRIMARY
 *     display's whichever monitor the window is on, and exclusive fullscreen
 *     bypasses the compositor: dm_clock_source uses its vblanks (the phase)
 *     and its measured rate only for a window on the primary monitor, not in
 *     exclusive fullscreen, and within DM_LOCK_TOL of the monitor's reported
 *     rate; otherwise the pacing locks the rate alone, at the reported rate.
 *     The measurement (dm_meas_step, display.h) is kept across samples the
 *     compositor does not give (a pause, a focus change), a period that
 *     wobbles by a tick and odd timestamps; only a mode change or a minute
 *     without timing drops it.
 * and publishes them under a sequence lock: the emulation thread reads them
 * at each vblank without a system call (measured: DwmGetCompositionTimingInfo
 * takes 14 us on average but up to 2.3 ms; QueryDisplayConfig ~30-100 us).
 *
 * ILLBLEED_DISPLAY_LOCK=0: no display clock (the old pacing at the guest's own
 * rate).  ILLBLEED_DISPLAY_LOCK_HZ=<hz>: a virtual display of that rate, its
 * vblanks starting at dclock_start (headless measurements; the frame log's
 * qpc_ms column is on the same clock).
 */
#include "display.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>
#pragma comment(lib, "dwmapi.lib")

#define DC_PERIOD_MS 250

static volatile LONG g_seq;          /* odd while the thread writes */
static double g_hz, g_period;        /* published: monitor Hz, measured period (ticks) */
static int64_t g_vb;                 /* published: a vblank time (QPC ticks) */
static int g_src;                    /* published: dm_clock_source (DM_CLOCK_PHASE: g_vb / g_period valid) */
static volatile LONG g_started;
static int g_off;                    /* ILLBLEED_DISPLAY_LOCK=0 */
static double g_virtual_hz;          /* ILLBLEED_DISPLAY_LOCK_HZ */
static int64_t g_virtual_t0;

static void dc_publish(double hz, int64_t vb, double period, int src) {
    InterlockedIncrement(&g_seq);
    MemoryBarrier();
    g_hz = hz;
    g_vb = vb;
    g_period = period;
    g_src = src;
    MemoryBarrier();
    InterlockedIncrement(&g_seq);
}

static DWORD WINAPI dc_thread(LPVOID arg) {
    (void)arg;
    LARGE_INTEGER qpf;
    QueryPerformanceFrequency(&qpf);
    const double f = (double)qpf.QuadPart;
    dm_meas m;                   /* the compositor's measured period (dm_meas_step: kept across gaps) */
    memset(&m, 0, sizeof m);
    double last_hz = -1.0;
    int last_src = -1;
    unsigned kept = 0;           /* span restarts that kept the measured period (logged sparsely) */
    for (;;) {
        double hz = 0.0;
        int primary = 0, exclusive = 0;
        display_window_monitor(&hz, &primary, &exclusive);
        int64_t vb = 0;
        double dwm_hz = 0.0;
        DWM_TIMING_INFO ti;
        memset(&ti, 0, sizeof ti);
        ti.cbSize = sizeof ti;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        /* sampled only while it could be used (a window on the primary
         * monitor, not exclusive); what was measured is kept meanwhile */
        int sampled = hz > 0.0 && primary && !exclusive && SUCCEEDED(DwmGetCompositionTimingInfo(NULL, &ti)) &&
                      ti.qpcRefreshPeriod > 0 && ti.qpcVBlank > 0;
        double before = m.measured;
        int ev = dm_meas_step(&m, sampled, sampled ? (int64_t)ti.qpcVBlank : 0,
                              sampled ? (double)ti.qpcRefreshPeriod : 0.0, now.QuadPart, f);
        if (ev == DM_MEAS_MODE || ev == DM_MEAS_EXPIRED)
            fprintf(stderr, "[display] clock: the measured %.4f Hz is dropped (%s): measuring again\n", f / before,
                    ev == DM_MEAS_MODE ? "the compositor's period changed: another mode"
                                       : "no compositor timing for 60 s");
        else if ((ev == DM_MEAS_ODD || ev == DM_MEAS_BACK) && m.measured > 0.0 && (kept++ < 5 || kept % 100 == 0))
            fprintf(stderr, "[display] clock: the measuring span starts again (%s; %u so far); the measured %.4f Hz is kept\n",
                    ev == DM_MEAS_ODD ? "timestamps not a whole number of periods apart" : "the vblank time went back",
                    kept, f / m.measured);
        if (m.measured > 0.0) {
            dwm_hz = f / m.measured;
            vb = m.vb;   /* the latest vblank the compositor gave: with the measured period, the phase */
        }
        /* the compositor's clock is this monitor's when the window is on the
         * primary monitor and its rate is near the reported one (0.5%: 60 vs
         * 59.94 is the same monitor).  The reported rate can be a rounded one
         * (a 59.94 Hz mode as 60), so the measured one wins then. */
        int src = dm_clock_source(hz, primary, exclusive, dwm_hz, DM_LOCK_TOL);
        double reported = hz;
        double period = 0.0;
        if (src == DM_CLOCK_PHASE) {
            hz = dwm_hz;
            period = m.measured;
        } else vb = 0;
        if (fabs(hz - last_hz) > 0.005 || src != last_src) {
            if (hz > 0.0)
                fprintf(stderr, "[display] clock: the window's monitor (%s) reports %.3f Hz; sync to display uses %.4f Hz, %s\n",
                        exclusive ? "exclusive fullscreen" : primary ? "primary" : "secondary", reported, hz,
                        src == DM_CLOCK_PHASE ? "measured from the compositor's vblanks: phase-locked to the primary display"
                                              : dm_clock_source_text(src));
            last_hz = hz;
            last_src = src;
        }
        dc_publish(hz, vb, period, src);
        Sleep(DC_PERIOD_MS);
    }
}

void dclock_start(void) {
    if (InterlockedExchange(&g_started, 1)) return;
    const char *off = getenv("ILLBLEED_DISPLAY_LOCK");
    g_off = off && off[0] == '0';
    const char *vh = getenv("ILLBLEED_DISPLAY_LOCK_HZ");
    if (vh && vh[0]) g_virtual_hz = atof(vh);
    if (g_off) {
        fprintf(stderr, "[display] sync to display off (ILLBLEED_DISPLAY_LOCK=0): paced at the game's own field rate\n");
        return;
    }
    if (g_virtual_hz > 0.0) {
        LARGE_INTEGER t, q;
        QueryPerformanceFrequency(&q);
        QueryPerformanceCounter(&t);
        g_virtual_t0 = t.QuadPart;
        fprintf(stderr, "[display] clock: a virtual display at %.3f Hz (ILLBLEED_DISPLAY_LOCK_HZ), vblanks from qpc_ms %.3f\n",
                g_virtual_hz, (double)t.QuadPart * 1000.0 / (double)q.QuadPart);
        return;
    }
    HANDLE h = CreateThread(NULL, 64 * 1024, dc_thread, NULL, 0, NULL);
    if (h) {
        SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL);
        CloseHandle(h);
    }
}

int dclock_get(double *hz, int64_t *vblank_qpc, double *period_ticks, int *source) {
    if (g_off || !g_started) {
        *hz = 0.0;
        *vblank_qpc = 0;
        *period_ticks = 0.0;
        if (source) *source = DM_CLOCK_NONE;
        return 0;
    }
    if (g_virtual_hz > 0.0) {
        static double f;
        if (!f) {
            LARGE_INTEGER q;
            QueryPerformanceFrequency(&q);
            f = (double)q.QuadPart;
        }
        *hz = g_virtual_hz;
        *vblank_qpc = g_virtual_t0;
        *period_ticks = f / g_virtual_hz;
        if (source) *source = DM_CLOCK_VIRTUAL;
        return 1;
    }
    for (int tries = 0; tries < 256; tries++) {
        LONG s0 = g_seq;
        MemoryBarrier();
        if (s0 & 1) { YieldProcessor(); continue; }
        double h = g_hz, p = g_period;
        int64_t v = g_vb;
        int src = g_src;
        MemoryBarrier();
        if (g_seq != s0) continue;
        *hz = h;
        *vblank_qpc = v;
        *period_ticks = p;
        if (source) *source = src;
        return src == DM_CLOCK_PHASE;
    }
    return -1;   /* the thread kept writing: outputs untouched, the caller keeps its last values */
}
#else
void dclock_start(void) {}
int dclock_get(double *hz, int64_t *vblank_qpc, double *period_ticks, int *source) {
    *hz = 0.0;
    *vblank_qpc = 0;
    *period_ticks = 0.0;
    if (source) *source = DM_CLOCK_NONE;
    return 0;
}
#endif
