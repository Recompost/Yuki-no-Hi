/* PowerVR2 (CLX2) display timing (SPG) and the few PVR registers the boot
 * path needs to read back.
 *
 * Timing is derived from the registers as the game programs them:
 *   SPG_LOAD     0x005F80D8  vcount [25:16] (lines - 1), hcount [9:0] (pixels - 1)
 *   SPG_CONTROL  0x005F80D0  interlace [4]
 *   FB_R_CTRL    0x005F8044  vclk_div [23]: 1 = 27 MHz pixel clock (VGA), 0 = 13.5 MHz
 *   SPG_VBLANK_INT 0x005F80CC vblank-in line [9:0], vblank-out line [25:16]
 *   SPG_HBLANK_INT 0x005F80C8 line_comp_val [9:0], mode [13:12], hblank_in_interrupt [25:16]
 *   SPG_VBLANK   0x005F80DC  vbstart [9:0], vbend [25:16]  (SPG_STATUS.vsync)
 *   SPG_HBLANK   0x005F80D4  hbstart [9:0], hbend [25:16]  (SPG_STATUS.hblank)
 * line period = (hcount + 1) / pixel clock, halved when interlaced (the line
 * counter then counts half-lines, 525 per field), field = (vcount + 1) lines.
 * NTSC 480i and VGA both come out at 59.94 fields/s.  The pixel clock is its
 * own crystal (hardware: VGA 59.9383 Hz by the AICA RTC, nominal 59.9401),
 * not the SH-4's, so a line is not a whole number of CPU cycles: the field
 * is lines x (hcount + 1) pixel clocks converted to CPU cycles once
 * (rounded; VGA at 199.49 MHz: 3,328,230 cycles, 59.9401 Hz), and line L of a field
 * starts ceil(L x field / lines) cycles into it.  (Until v0.6.0 a line was
 * rounded to whole cycles: 6356 x 525 at 200 MHz = 59.9358 Hz.)
 *
 * SPG_STATUS 0x005F810C: scanline [9:0], fieldnum [10], blank [11],
 * hsync [12], vsync [13], computed from c->cycles.
 *
 * Interrupts (SB_ISTNRM): bit 3 at the vblank-in line, bit 4 at the
 * vblank-out line, bit 5 per SPG_HBLANK_INT mode (0: at line_comp_val,
 * 1: every line_comp_val lines, 2: every line).  Writing STARTRENDER
 * (0x005F8014) renders the TA's list into VRAM (pvr_display.c) and raises
 * render-done (bits 0-2) a little later.  Each vblank-in scans out the
 * framebuffer to the window (pvr_vblank).
 *
 * Host pacing: at each vblank-in the host sleeps until real time catches up
 * with guest time, so the guest runs at its field rate (VGA and 480i
 * 59.938 Hz, D2's 263-line boot mode 59.826 Hz).  ILLBLEED_FAST=1 disables.
 *
 * Sync to display (display.h dm_display_lock, display_clock.c): when the
 * window's monitor runs at k x the field rate within 0.5%, a field is paced
 * at k display refreshes instead, and each vblank's due time is pulled
 * towards PHASE_MS after a display vblank (at most PHASE_STEP_MS a field), so
 * every field is handed to the presenter in the same refresh interval and
 * 30 fps content shows each picture for exactly 2 refreshes at 60 Hz.  Paced
 * at its own rate, a 59.938 Hz guest on a 60.000 Hz display repeated a
 * refresh every 16 s, with seconds of 1 / 3 cadence around it while
 * hand-overs straddled a refresh (owner's 0.5.2 report, snow valley); on a
 * 59.94 Hz display the beat is 9 minutes and its bad stretch minutes long.
 * ILLBLEED_DISPLAY_LOCK=0: the old pacing.  ILLBLEED_PACE_PHASE_MS: the target
 * phase (default 1.0 ms after the vblank).
 */
#include "sh4.h"
#include "sh4rt.h"
#include "pvr.h"
#include "aica.h"
#include "hostopt.h"
#include "gamedesc.h"
#include "display.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <timeapi.h>
#include <intrin.h>
#pragma comment(lib, "winmm.lib")
#endif

#define PVR_ID          0x005F8000u
#define PVR_REVISION    0x005F8004u
#define PVR_STARTRENDER 0x005F8014u
#define FB_R_CTRL       0x005F8044u
#define SPG_HBLANK_INT  0x005F80C8u
#define SPG_VBLANK_INT  0x005F80CCu
#define SPG_CONTROL     0x005F80D0u
#define SPG_HBLANK      0x005F80D4u
#define SPG_LOAD        0x005F80D8u
#define SPG_VBLANK      0x005F80DCu
#define SPG_STATUS      0x005F810Cu
#define TA_ISP_BASE     0x005F8128u
#define TA_NEXT_OPB     0x005F8134u
#define TA_ITP_CURRENT  0x005F8138u
#define TA_ISP_LIMIT    0x005F8130u
#define TA_LIST_INIT    0x005F8144u
#define TA_NEXT_OPB_INIT 0x005F8164u
#define TA_ALLOC_CTRL   0x005F8140u
#define TA_GLOB_TILE_CLIP 0x005F813Cu

#define CPU_HZ ((double)sh4rt_cpu_hz)   /* the SH-4 clock (sh4rt.h) */
/* Illbleed: render-done ~2.3 ms after STARTRENDER (the figure another Illbleed
 * port found to work); every other game: the console's times for the scene
 * (pvr_ta_render_times, render_done) */
#define RENDER_DONE_DELAY (4096u + 450000u)

/* timing state */
static uint64_t g_origin;      /* cycle at which field g_field0 line 0 began */
static uint64_t g_field0;
static uint64_t g_line_cyc;    /* g_frame_cyc / g_lines (rounded down; informational) */
static uint64_t g_frame_cyc;   /* CPU cycles per field */
static uint32_t g_lines, g_hcount;
static int g_interlace;

static int g_ev_spg, g_ev_render;
static uint64_t g_ev_spg_when;

/* stats / pacing */
static uint64_t g_vblanks, g_renders;
static int g_fast;
static volatile int g_ff;   /* spg_set_fast_forward: no pacing for a while (D2's cutscene fast-forward) */
#ifdef _WIN32
static LARGE_INTEGER g_qpf, g_pace_t0;
static double g_pace_due;      /* seconds after g_pace_t0 the last vblank was due */
static int g_rebase_next;      /* a state was loaded: restart the schedule at the next vblank */
static int g_pace_sleep;       /* ILLBLEED_PACE_SLEEP=1: wait with Sleep(ms) as before */
static LARGE_INTEGER g_stat_t0;
static uint64_t g_stat_v0, g_stat_cyc0;
/* sync to display (see the top) */
#define PHASE_GAIN    0.1
#define PHASE_STEP_MS 0.2
static double g_phase_ms = 1.0;     /* ILLBLEED_PACE_PHASE_MS */
static double g_lock_ratio;         /* the guest's speed while locked, 0 = not locked */
static int g_lock_k, g_lock_phase;  /* refreshes per field; phase-locked */
static double g_lock_hz, g_lock_guest;   /* the display and field rates of the lock (logged on change) */
static double g_dc_hz, g_dc_period; /* dclock_get's last values */
static int64_t g_dc_vb;
static int g_dc_ok;
static int g_dc_src, g_lock_src;    /* dm_clock_source: the display clock's, and the one last logged */
static double g_ph_sum, g_ph_max;   /* |phase error| (ms) of the statistics period */
static unsigned g_ph_n;
static void lock_update(double guest_hz);
#else
/* other hosts (docs/PORTABILITY.md): the same absolute schedule as the
 * Windows pacing below, on host.h time; the statistics lines stay Windows-only */
static int64_t g_px_t0;        /* host ticks the schedule started at */
static double g_px_due;        /* seconds after g_px_t0 the last vblank was due */
static int g_px_rebase;        /* restart the schedule at the next vblank */
#endif

static uint32_t reg(uint32_t a, uint32_t def) {
    uint32_t v = sh4rt_reg_get(a);
    return v ? v : def;
}

static uint32_t vblank_in_line(void)  { return reg(SPG_VBLANK_INT, 0x01500104u) & 0x3FFu; }
static uint32_t vblank_out_line(void) { return (reg(SPG_VBLANK_INT, 0x01500104u) >> 16) & 0x3FFu; }

static uint64_t field_of(uint64_t t) {
    return t < g_origin ? g_field0 : g_field0 + (t - g_origin) / g_frame_cyc;
}
/* cycles from the start of a field to the start of line L (0..g_lines;
 * line g_lines is the next field's line 0) */
static uint64_t line_off(uint32_t L) {
    return ((uint64_t)L * g_frame_cyc + g_lines - 1) / g_lines;
}
/* the line containing offset off (< g_frame_cyc) of a field: the largest L
 * with line_off(L) <= off */
static uint32_t line_at(uint64_t off) {
    return (uint32_t)(off * g_lines / g_frame_cyc);
}
static uint64_t field_start(uint64_t t) {
    return t < g_origin ? g_origin : g_origin + ((t - g_origin) / g_frame_cyc) * g_frame_cyc;
}
static uint32_t line_of(uint64_t t) {
    if (t < g_origin) return 0;
    return line_at((t - g_origin) % g_frame_cyc);
}

/* first time strictly after t at which line L begins */
static uint64_t next_line_start(uint64_t t, uint32_t L) {
    if (L >= g_lines) return UINT64_MAX;
    uint64_t s = field_start(t) + line_off(L);
    while (s <= t) s += g_frame_cyc;
    return s;
}

static uint64_t next_hblank_event(uint64_t t) {
    uint32_t hi = reg(SPG_HBLANK_INT, 0x031D0000u);
    uint32_t mode = (hi >> 12) & 3u, comp = hi & 0x3FFu;
    if (mode == 0) return next_line_start(t, comp);
    if (mode == 2 || (mode == 1 && comp <= 1))   /* the next line's start (lines tile the field exactly) */
        return field_start(t) + line_off(line_of(t) + 1);
    if (mode == 1) {
        uint64_t best = UINT64_MAX;
        for (uint32_t L = 0; L < g_lines; L += comp) {
            uint64_t s = next_line_start(t, L);
            if (s < best) best = s;
        }
        return best;
    }
    return UINT64_MAX;
}

static void spg_schedule(sh4_ctx *c, uint64_t after) {
    uint64_t n = next_line_start(after, vblank_in_line());
    uint64_t m = next_line_start(after, vblank_out_line());
    if (m < n) n = m;
    m = next_line_start(after, 0);          /* field boundary (stats, field number) */
    if (m < n) n = m;
    m = next_hblank_event(after);
    if (m < n) n = m;
    g_ev_spg_when = n;
    sh4rt_event_schedule(c, g_ev_spg, n);
}

static void spg_recompute(sh4_ctx *c) {
    uint32_t load = reg(SPG_LOAD, 0x01060359u);
    uint32_t vcount = (load >> 16) & 0x3FFu, hcount = load & 0x3FFu;
    int interlace = (sh4rt_reg_get(SPG_CONTROL) >> 4) & 1;
    /* pixel clocks per field, and the pixel clock (x2 interlaced: half-lines) */
    uint64_t pixhz = (((sh4rt_reg_get(FB_R_CTRL) >> 23) & 1) ? 27000000u : 13500000u) * (interlace ? 2u : 1u);
    uint32_t lines = vcount + 1;
    if (lines < 2) lines = 2;
    uint64_t frame = (sh4rt_cpu_hz * (hcount + 1) * lines + pixhz / 2) / pixhz;
    /* Every game but Illbleed: the console's VGA field, 59.9383 Hz by its RTC
     * (probe discs 2-4 and 9; findings d2.md fix item 12), 30 ppm longer than
     * the nominal 27 MHz pixel clock gives (3,328,330 cycles a field at
     * 199.494333 MHz, not 3,328,230).  NTSC and PAL are unmeasured and stay
     * nominal; STILLBLEED keeps its released timing. */
    if (pixhz == 27000000u && lines == 525 && !game_ops()->hw.released_model) frame = (frame * 3328330u + 3328230u / 2) / 3328230u;
    if (frame < (uint64_t)lines * 100u) frame = (uint64_t)lines * 100u;
    if (frame == g_frame_cyc && lines == g_lines && hcount == g_hcount && interlace == g_interlace) return;

    /* keep the current field and line across the change */
    uint64_t f = g_frame_cyc ? field_of(c->cycles) : 0;
    uint32_t line = g_frame_cyc ? line_of(c->cycles) : 0;
    if (line >= lines) line = lines - 1;
    g_lines = lines;
    g_hcount = hcount;
    g_interlace = interlace;
    g_frame_cyc = frame;
    g_line_cyc = frame / lines;
    g_origin = c->cycles - line_off(line);
    g_field0 = f;
    fprintf(stderr, "[spg] timing: %u lines, %llu cycles a field%s at %.6f MHz -> %.4f Hz (SPG_LOAD=0x%08X)\n",
            lines, (unsigned long long)frame, interlace ? " (interlaced)" : "", CPU_HZ / 1e6,
            CPU_HZ / (double)g_frame_cyc, load);
    sh4rt_event_cancel(c, g_ev_spg);
    spg_schedule(c, c->cycles);
}

#define PR_SLOTS 64
static uint32_t g_pr_v[PR_SLOTS], g_pr_n[PR_SLOTS];

static void sample_pr(uint32_t pr) {
    for (int i = 0; i < PR_SLOTS; i++)
        if (g_pr_n[i] && g_pr_v[i] == pr) { g_pr_n[i]++; return; }
    for (int i = 0; i < PR_SLOTS; i++)
        if (!g_pr_n[i]) { g_pr_v[i] = pr; g_pr_n[i] = 1; return; }
}

/* host-time profile (sh4rt.h): per vblank interval, the host work of the
 * emulation thread and its parts; underrun events of the host output */
static int64_t g_prof[HOSTPROF_COUNT];
#ifdef _WIN32
static int64_t g_work_t0;               /* host time the interval's work began */
static double g_stall_log;              /* ILLBLEED_STALL_LOG threshold (ms), 0 off */
static double g_disc_slow = 20.0;       /* ILLBLEED_DISC_SLOW_MS: [disc] line above this (ms; 0 = every interval with reads, -1 off) */
static double g_stall_max, g_stall_max_part[HOSTPROF_COUNT];
static uint64_t g_stall_max_vb;
static double g_recent[64];             /* the last 64 intervals' work (ms) */
static double g_lag_ms;                 /* emulation behind real time at the last vblank (ms) */
static double g_lag_recent[64];
static double g_over_recent[64];        /* how late each pacing wait woke up (ms) */
static double g_over_sum, g_over_max;   /* the same over the 5 s statistics period */
static unsigned g_over_n;
static uint64_t g_underruns_seen;
static double g_cpu_recent[64];         /* emulation thread CPU time per interval (ms) */
static uint64_t g_cpu_last;             /* GetThreadTimes kernel+user (100 ns) */
/* the work's own kernel / user time and the process's page faults (soft and
 * hard), from the work start; for the longest interval of each [spg] line */
static uint64_t g_ku_k0, g_ku_u0;
static uint32_t g_ku_pf0;
static double g_stall_max_kern, g_stall_max_user;
static uint32_t g_stall_max_pf;
static uint32_t g_mem_pf0, g_mem_hard0;   /* at the last [spg] line */
static int g_mem_have, g_mem_hard_have;
static double g_flush_max;               /* the longest stderr write-out this period (logfile.c) */
static unsigned g_flush_slow;
static double g_between_max;             /* time between intervals that is not the pacing wait */
static uint64_t g_between_vb;

/* How much of each interval's work the emulation thread was actually
 * running (its cycle time against the TSC, two cheap calls per vblank: a
 * slow field at ~100% ran slow - too much work, a contended or clocked-down
 * core - one far below was descheduled), and for the frame log
 * (ILLBLEED_FRAME_LOG) how many cores other processes kept busy meanwhile. */
static uint64_t g_fl_cyc0;              /* thread cycle time at the work start */
static uint64_t g_fl_tsc0, g_fl_qpc0;   /* TSC rate calibration */
static uint64_t g_fl_sys0, g_fl_proc0;  /* system / process busy time (100 ns) at the last record */
static int64_t g_fl_wall0;
static int g_fl_calib;
static double g_last_run;              /* percent of the last interval's work the thread ran */
static double g_stall_max_run;
/* calib mode: busy fraction of the SMT sibling of the CPU we are on, over
 * the last record's interval (per-CPU idle times from ntdll) */
typedef struct { LARGE_INTEGER idle, kernel, user, r1[2]; ULONG r2; } fl_ppi;
typedef LONG (WINAPI *fl_nqsi_fn)(ULONG, PVOID, ULONG, PULONG);
static double fl_sibling_busy(int64_t now_qpc, unsigned cpu) {
    static fl_nqsi_fn q;
    static fl_ppi prev[64];
    static int64_t prev_t;
    if (!q) q = (fl_nqsi_fn)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQuerySystemInformation");
    fl_ppi cur[64];
    ULONG got = 0;
    if (!q || q(8 /* SystemProcessorPerformanceInformation */, cur, sizeof cur, &got) != 0) return -1;
    unsigned n = got / sizeof(fl_ppi), sib = cpu ^ 1u;
    double r = -1;
    if (prev_t && sib < n && now_qpc > prev_t) {
        double wall = (double)(now_qpc - prev_t) * 1e7 / (double)g_qpf.QuadPart;
        double idle = (double)(cur[sib].idle.QuadPart - prev[sib].idle.QuadPart);
        r = 1.0 - idle / wall;
        if (r < 0) r = 0;
    }
    memcpy(prev, cur, n * sizeof(fl_ppi));
    prev_t = now_qpc;
    return r;
}
static uint64_t ft64(FILETIME f) { return (uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime; }
/* the process's page faults (soft + hard) and working set (K32GetProcessMemoryInfo,
 * found at run time; a microsecond or so) */
typedef struct { DWORD cb, faults; SIZE_T peak_ws, ws, a, b, c, d, pagefile, peak_pagefile; } spg_pmc;
typedef BOOL(WINAPI *spg_gpmi_fn)(HANDLE, spg_pmc *, DWORD);
static int proc_mem(uint32_t *faults, double *ws_mb) {
    static spg_gpmi_fn fn;
    static int tried;
    if (!tried) {
        tried = 1;
        fn = (spg_gpmi_fn)(void (*)(void))GetProcAddress(GetModuleHandleA("kernel32.dll"), "K32GetProcessMemoryInfo");
    }
    spg_pmc pm;
    memset(&pm, 0, sizeof pm);
    if (!fn || !fn(GetCurrentProcess(), &pm, sizeof pm)) return 0;
    *faults = pm.faults;
    if (ws_mb) *ws_mb = (double)pm.ws / 1048576.0;
    return 1;
}
static void ku_now(uint64_t *k, uint64_t *u) {
    FILETIME c, e, kk, uu;
    if (!GetThreadTimes(GetCurrentThread(), &c, &e, &kk, &uu)) { *k = *u = 0; return; }
    *k = ft64(kk);
    *u = ft64(uu);
}
static uint64_t fl_tsc(void) {
#if defined(_M_X64) || defined(__x86_64__)
    return __rdtsc();
#else
    return 0;
#endif
}
static void fl_work_start(void) {
    ULONG64 c = 0;
    QueryThreadCycleTime(GetCurrentThread(), &c);
    g_fl_cyc0 = c;
}
/* percent of `work_ms` the emulation thread ran (every interval: the [spg]
 * line's "ran" of its longest one tells a CPU-bound stall from a thread the
 * host did not schedule) */
static double fl_run_pct(int64_t now_qpc, double work_ms) {
    ULONG64 c = 0;
    QueryThreadCycleTime(GetCurrentThread(), &c);
    uint64_t tsc = fl_tsc();
    double run = 0.0;
    if (!g_fl_tsc0) { g_fl_tsc0 = tsc; g_fl_qpc0 = (uint64_t)now_qpc; }
    else if (g_fl_cyc0 && work_ms > 0 && (uint64_t)now_qpc > g_fl_qpc0) {
        double tsc_per_ms = (double)(tsc - g_fl_tsc0) / ((double)((uint64_t)now_qpc - g_fl_qpc0) * 1000.0 / (double)g_qpf.QuadPart);
        if (tsc_per_ms > 0) run = 100.0 * (double)(c - g_fl_cyc0) / (tsc_per_ms * work_ms);
    }
    return run;
}
/* frame log: other processes' busy cores and our other threads' since the last call */
static uint64_t g_fl_thr0;   /* this thread's CPU time (100 ns) at the last record */
static void fl_sample(int64_t now_qpc, double *others, double *own) {
    FILETIME tc, te, tk, tu;
    uint64_t thr = GetThreadTimes(GetCurrentThread(), &tc, &te, &tk, &tu) ? ft64(tk) + ft64(tu) : 0;
    *own = 0.0;
    FILETIME id, k, u, c0, e0, pk, pu;
    *others = 0.0;
    if (GetSystemTimes(&id, &k, &u) && GetProcessTimes(GetCurrentProcess(), &c0, &e0, &pk, &pu)) {
        uint64_t sys = ft64(k) + ft64(u) - ft64(id), proc = ft64(pk) + ft64(pu);
        if (g_fl_wall0 && now_qpc > g_fl_wall0) {
            double wall = (double)(now_qpc - g_fl_wall0) * 1e7 / (double)g_qpf.QuadPart;   /* 100 ns */
            double o = ((double)(sys - g_fl_sys0) - (double)(proc - g_fl_proc0)) / wall;
            *others = o > 0 ? o : 0.0;
            double w = ((double)(proc - g_fl_proc0) - (double)(thr - g_fl_thr0)) / wall;   /* our other threads */
            *own = w > 0 ? w : 0.0;
        }
        g_fl_thr0 = thr;
        g_fl_sys0 = sys;
        g_fl_proc0 = proc;
        g_fl_wall0 = now_qpc;
    }
}

/* CPU time the emulation thread got: far below its work time means the host
 * did not schedule it (other processes, low priority), not too much work */
static double thread_cpu_ms(void) {
    FILETIME c0, e0, k, u;
    if (!GetThreadTimes(GetCurrentThread(), &c0, &e0, &k, &u)) return 0.0;
    uint64_t t = ((uint64_t)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((uint64_t)u.dwHighDateTime << 32 | u.dwLowDateTime);
    double d = g_cpu_last ? (double)(t - g_cpu_last) / 10000.0 : 0.0;
    g_cpu_last = t;
    return d;
}
#endif

static int g_in_vblank;   /* inside pvr_vblank (spg_event) */
/* the interval's time in none of the named parts: translated code, MMIO, the
 * scheduler.  Pad reads inside pvr_vblank (the overlay's) are in VBLANK already
 * and are not taken off twice; the statistics lines have their own part. */
static double rest_of(const double *p, double work) {
    double r = work - p[HOSTPROF_RENDER] - p[HOSTPROF_GD] - p[HOSTPROF_AICA] - p[HOSTPROF_VBLANK] -
               (p[HOSTPROF_INPUT] - p[HOSTPROF_INPUT_VB]) - p[HOSTPROF_LOG];
    return r > 0 ? r : 0.0;
}

int64_t hostprof_ticks(void) { return host_ticks(); }
void hostprof_add(int kind, int64_t ticks) {
    if (kind >= 0 && kind < HOSTPROF_COUNT) g_prof[kind] += ticks;
    if (kind == HOSTPROF_INPUT && g_in_vblank) g_prof[HOSTPROF_INPUT_VB] += ticks;   /* the overlay's: in VBLANK already */
}
static double g_gpu_ms, g_gpu_ms_max;   /* this interval: GPU time of the renders completed, the longest one */
static double g_gpu_ms_vb;              /* this vblank (the frame log) */
void hostprof_gpu_ms(double ms) {
    if (ms < 0) return;   /* no timestamp */
    g_gpu_ms += ms;
    g_gpu_ms_vb += ms;
    if (ms > g_gpu_ms_max) g_gpu_ms_max = ms;
}
static uint32_t g_cnt[HOSTCNT_COUNT];
void hostprof_count(int kind, uint32_t n) {
    if (kind >= 0 && kind < HOSTCNT_COUNT) g_cnt[kind] += n;
}

/* per-vblank frame records: ring for the overlay graph, optional CSV log,
 * percentile summary at exit */
static hostprof_frame g_hist[HOSTPROF_HISTORY];
static uint64_t g_hist_n;               /* records written */
static FILE *g_frame_log;
static float *g_sum_work, *g_sum_int;   /* every record's work / interval, for the summary */
static size_t g_sum_n, g_sum_cap;
static double g_sum_part[HOSTPROF_COUNT + 2];
static uint64_t g_sum_v0;               /* summary from this vblank on (ILLBLEED_FRAME_STATS_FROM) */

int hostprof_history(hostprof_frame *out, int n) {
    if (n > HOSTPROF_HISTORY) n = HOSTPROF_HISTORY;
    if ((uint64_t)n > g_hist_n) n = (int)g_hist_n;
    for (int i = 0; i < n; i++) out[i] = g_hist[(g_hist_n - (uint64_t)n + (uint64_t)i) % HOSTPROF_HISTORY];
    return n;
}
double hostprof_field_ms(void) { return g_frame_cyc ? (double)g_frame_cyc / CPU_HZ * 1000.0 : 1000.0 / 59.94; }

/* bug reports (bugreport.c, emulation thread): malloc'd copies of the
 * session's per-vblank work and interval times (the data of the [frametime]
 * summary at exit); returns their count, 0 (nothing allocated) if none */
size_t hostprof_session_copy(float **work, float **interval, uint64_t *from_vblank) {
    *work = *interval = NULL;
    *from_vblank = g_sum_v0;
    if (!g_sum_n) return 0;
    *work = (float *)malloc(g_sum_n * sizeof(float));
    *interval = (float *)malloc(g_sum_n * sizeof(float));
    if (!*work || !*interval) { free(*work); free(*interval); *work = *interval = NULL; return 0; }
    memcpy(*work, g_sum_work, g_sum_n * sizeof(float));
    memcpy(*interval, g_sum_int, g_sum_n * sizeof(float));
    return g_sum_n;
}

static int cmp_float(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}
static float pct(float *v, size_t n, double p) {
    if (!n) return 0.f;
    size_t i = (size_t)(p * (double)(n - 1) + 0.5);
    return v[i];
}
static void frame_summary(void) {
    if (g_frame_log) { fclose(g_frame_log); g_frame_log = NULL; }
    if (g_sum_n < 2) return;
    double n = (double)g_sum_n;
    qsort(g_sum_work, g_sum_n, sizeof(float), cmp_float);
    qsort(g_sum_int, g_sum_n, sizeof(float), cmp_float);
    fprintf(stderr, "[frametime] %zu vblanks from %llu: work p50 %.2f p95 %.2f p99 %.2f max %.2f ms | interval p50 %.2f "
                    "p95 %.2f p99 %.2f max %.2f ms | mean sh4 %.2f render %.2f (list %.2f, gpu wait %.2f) aica %.2f "
                    "vblank %.2f disc %.2f ms\n",
            g_sum_n, (unsigned long long)g_sum_v0, pct(g_sum_work, g_sum_n, .5), pct(g_sum_work, g_sum_n, .95),
            pct(g_sum_work, g_sum_n, .99), g_sum_work[g_sum_n - 1], pct(g_sum_int, g_sum_n, .5),
            pct(g_sum_int, g_sum_n, .95), pct(g_sum_int, g_sum_n, .99), g_sum_int[g_sum_n - 1],
            g_sum_part[HOSTPROF_COUNT] / n, g_sum_part[HOSTPROF_RENDER] / n, g_sum_part[HOSTPROF_RLIST] / n,
            g_sum_part[HOSTPROF_GPU] / n, g_sum_part[HOSTPROF_AICA] / n, g_sum_part[HOSTPROF_VBLANK] / n,
            g_sum_part[HOSTPROF_GD] / n);
}

#ifdef _WIN32
static double g_last_wait_ms;           /* the pacing wait before this interval */
static int64_t g_last_vb_t;             /* QPC of the previous vblank */
static void frame_record(LARGE_INTEGER now, double work, const double *part) {
    hostprof_frame *f = &g_hist[g_hist_n % HOSTPROF_HISTORY];
    double tick_ms = 1000.0 / (double)g_qpf.QuadPart;
    uint64_t ur = 0, dr = 0;
    uint32_t fill = 0;
    audio_out_stats(&ur, &dr, &fill);
    f->vblank = g_vblanks;
    f->work = (float)work;
    f->render = (float)part[HOSTPROF_RENDER];
    f->rlist = (float)part[HOSTPROF_RLIST];
    f->gpu = (float)part[HOSTPROF_GPU];
    f->aica = (float)part[HOSTPROF_AICA];
    f->gd = (float)part[HOSTPROF_GD];
    f->vblank_ms = (float)part[HOSTPROF_VBLANK];
    double sh4 = work - part[HOSTPROF_RENDER] - part[HOSTPROF_AICA] - part[HOSTPROF_GD] - part[HOSTPROF_VBLANK];
    f->sh4 = (float)(sh4 > 0 ? sh4 : 0);
    f->wait = (float)g_last_wait_ms;
    f->interval = g_last_vb_t ? (float)((double)(now.QuadPart - g_last_vb_t) * tick_ms) : 0.f;
    f->lag = (float)g_lag_ms;
    f->underruns = (uint32_t)ur;
    g_last_vb_t = now.QuadPart;
    g_hist_n++;
    if (g_frame_log) {
        double run = g_last_run, others = 0, own = 0, calib = 0, sib = -1;
        fl_sample(now.QuadPart, &others, &own);
        unsigned cpu_now = (unsigned)GetCurrentProcessorNumber();
        if (g_fl_calib) {
            sib = fl_sibling_busy(now.QuadPart, cpu_now);   /* ILLBLEED_FRAME_LOG_CALIB=1 */
            LARGE_INTEGER a, b;
            QueryPerformanceCounter(&a);
            /* an L1-resident pointer chase: latency-bound, so it slows with
             * the core clock but hardly with a busy SMT sibling */
            static volatile uint8_t chase[64];
            static int ready;
            if (!ready) { for (int i = 0; i < 64; i++) chase[i] = (uint8_t)((i * 37 + 11) & 63); ready = 1; }
            uint32_t x = (uint32_t)now.QuadPart & 63;
            for (int i = 0; i < 20000; i++) x = chase[x];   /* volatile reads: the loop stays */
            QueryPerformanceCounter(&b);
            calib = (double)(b.QuadPart - a.QuadPart) * 1e6 / (double)g_qpf.QuadPart;
        }
        fprintf(g_frame_log, "%llu,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.2f,%u,%.0f,%.2f,%.2f,%u,%u,%u,%.1f,%u,%.2f,%.3f,%.3f,%.3f\n",
                (unsigned long long)f->vblank, f->work, f->sh4, f->render, f->rlist, f->gpu, f->aica, f->gd, f->vblank_ms,
                f->wait, f->interval, f->lag, f->underruns, run, others, own, g_cnt[HOSTCNT_TEX_DECODE],
                g_cnt[HOSTCNT_TEX_UPLOAD], g_cnt[HOSTCNT_PIPELINE], calib, cpu_now, sib, part[HOSTPROF_INPUT], g_gpu_ms_vb, (double)now.QuadPart * tick_ms);
    }
    g_gpu_ms_vb = 0;
    if (g_frame_log && (g_hist_n & 15) == 0) fflush(g_frame_log);
    if (g_vblanks >= g_sum_v0 && work > 0 && f->interval > 0) {
        if (g_sum_n == g_sum_cap) {
            size_t nc = g_sum_cap ? g_sum_cap * 2 : 4096;
            float *a = (float *)realloc(g_sum_work, nc * sizeof(float)), *b = a ? (float *)realloc(g_sum_int, nc * sizeof(float)) : NULL;
            if (a) g_sum_work = a;
            if (b) g_sum_int = b;
            if (!a || !b) return;
            g_sum_cap = nc;
        }
        g_sum_work[g_sum_n] = f->work;
        g_sum_int[g_sum_n] = f->interval;
        g_sum_n++;
        for (int k = 0; k < HOSTPROF_COUNT; k++) g_sum_part[k] += part[k];
        g_sum_part[HOSTPROF_COUNT] += f->sh4;
    }
}

static void profile_interval(LARGE_INTEGER now) {
    double tick_ms = 1000.0 / (double)g_qpf.QuadPart;
    double work = g_work_t0 ? (double)(now.QuadPart - g_work_t0) * tick_ms : 0.0;
    double part[HOSTPROF_COUNT];
    for (int k = 0; k < HOSTPROF_COUNT; k++) { part[k] = (double)g_prof[k] * tick_ms; g_prof[k] = 0; }
    const double gpu_ms = g_gpu_ms, gpu_ms_max = g_gpu_ms_max;   /* GPU time of the renders completed (timestamps) */
    g_gpu_ms = g_gpu_ms_max = 0;
    g_last_run = fl_run_pct(now.QuadPart, work);
    double kern_ms = 0, user_ms = 0;
    uint32_t pf_now = 0, pf_d = 0;
    {
        uint64_t k, u;
        ku_now(&k, &u);
        if (g_ku_k0 || g_ku_u0) { kern_ms = (double)(k - g_ku_k0) / 1e4; user_ms = (double)(u - g_ku_u0) / 1e4; }
        if (proc_mem(&pf_now, NULL) && g_ku_pf0) pf_d = pf_now - g_ku_pf0;
    }
    frame_record(now, work, part);
    {   /* an interval with slow disc reads: which part of them (gdrom.c) */
        gdrom_times gt;
        gdrom_times_take(&gt);
        char on_thread[96] = "";
        if (gt.async_reads)
            snprintf(on_thread, sizeof on_thread, " | %u of the reads on the disc thread (the game did not wait for them)",
                     gt.async_reads);
        if (g_disc_slow >= 0 && gt.reads && gt.ms >= g_disc_slow)
            fprintf(stderr, "[disc] vblank %llu: %.1f ms in %u read(s) of %u sectors (slowest %.1f ms: FAD %u + %u) = "
                            "first-read checks %.1f (%u chunks: file %.1f, CRC %.1f) + file reads %.1f (%u) + copy %.1f + "
                            "other %.1f | thread kernel %.0f, user %.0f ms; %u page faults; the interval: %.1f ms work, ran %.0f%%%s\n",
                    (unsigned long long)g_vblanks, gt.ms, gt.reads, gt.sectors, gt.max_ms, gt.max_fad, gt.max_count,
                    gt.check_io_ms + gt.check_crc_ms, gt.chunks, gt.check_io_ms, gt.check_crc_ms, gt.read_io_ms, gt.runs,
                    gt.copy_ms, gt.ms - gt.check_io_ms - gt.check_crc_ms - gt.read_io_ms - gt.copy_ms, gt.kernel_ms,
                    gt.user_ms, gt.faults, work, g_last_run, on_thread);
    }
    g_recent[g_vblanks & 63] = work;
    g_lag_recent[g_vblanks & 63] = g_lag_ms;
    g_cpu_recent[g_vblanks & 63] = thread_cpu_ms();   /* this interval's work and the pacing wait before it */
    if (work > g_stall_max) {
        g_stall_max = work;
        g_stall_max_vb = g_vblanks;
        g_stall_max_run = g_last_run;
        g_stall_max_kern = kern_ms;
        g_stall_max_user = user_ms;
        g_stall_max_pf = pf_d;
        memcpy(g_stall_max_part, part, sizeof part);
    }
    {   /* an interval past the stall watch's threshold: what the thread was doing (stallwatch.c) */
        static char sw[4096];   /* named stack frames: not on the emulation thread's stack */
        /* the work that is about the same every vblank: a slow host core shows here too */
        stallwatch_note_fixed(part[HOSTPROF_AICA] + part[HOSTPROF_VBLANK], work);
        if (stallwatch_report(sw, sizeof sw, work)) {
            unsigned sl = 0;   /* the stderr write-outs so far this period (the [spg] line takes the rest) */
            double fl = sh4rt_log_flush_take(&sl);
            if (fl > g_flush_max) g_flush_max = fl;
            g_flush_slow += sl;
            fprintf(stderr, "[stallwatch] vblank %llu: %.1f ms work (render %.1f = gpu wait %.1f + list %.1f + pipelines %.1f + "
                            "GPU memory %.1f + texture copies %.1f + rest, "
                            "gpu time %.1f (longest %.1f); disc %.1f, aica %.1f, vblank %.1f, "
                            "pad %.1f, statistics lines %.1f, SH-4 and the rest %.1f; ran %.0f%%, thread kernel %.0f "
                            "user %.0f ms, %u page faults; longest stderr write-out %.1f ms this period; %u texture decodes, %u uploads, "
                            "%u GPU allocations, %u GPU images freed, %u pipelines) | %s\n",
                    (unsigned long long)g_vblanks, work, part[HOSTPROF_RENDER], part[HOSTPROF_GPU], part[HOSTPROF_RLIST],
                    part[HOSTPROF_VK_PIPE], part[HOSTPROF_VK_MEM], part[HOSTPROF_VK_TEX],
                    gpu_ms, gpu_ms_max, part[HOSTPROF_GD], part[HOSTPROF_AICA],
                    part[HOSTPROF_VBLANK], part[HOSTPROF_INPUT], part[HOSTPROF_LOG], rest_of(part, work), g_last_run,
                    kern_ms, user_ms, pf_d, g_flush_max, g_cnt[HOSTCNT_TEX_DECODE], g_cnt[HOSTCNT_TEX_UPLOAD],
                    g_cnt[HOSTCNT_GPU_REALLOC], g_cnt[HOSTCNT_GPU_FREE], g_cnt[HOSTCNT_PIPELINE], sw);
        }
    }
    if (g_stall_log > 0 && work > g_stall_log)
        fprintf(stderr, "[stall] vblank %llu: %.1f ms host work (render %.1f = list %.1f + gpu wait %.1f + rest; "
                        "gpu time %.1f, longest %.1f; "
                        "disc %.1f, aica %.1f, vblank %.1f, pad %.1f, statistics lines %.1f, other %.1f; ran %.0f%%) | "
                        "%u texture decodes, "
                        "%u uploads, %u GPU allocations, %u GPU images freed, %u pipelines\n",
                (unsigned long long)g_vblanks, work, part[HOSTPROF_RENDER], part[HOSTPROF_RLIST], part[HOSTPROF_GPU],
                gpu_ms, gpu_ms_max,
                part[HOSTPROF_GD], part[HOSTPROF_AICA], part[HOSTPROF_VBLANK], part[HOSTPROF_INPUT], part[HOSTPROF_LOG],
                rest_of(part, work), g_last_run, g_cnt[HOSTCNT_TEX_DECODE],
                g_cnt[HOSTCNT_TEX_UPLOAD], g_cnt[HOSTCNT_GPU_REALLOC], g_cnt[HOSTCNT_GPU_FREE], g_cnt[HOSTCNT_PIPELINE]);
    memset(g_cnt, 0, sizeof g_cnt);
    uint64_t ur = 0, dr = 0;
    uint32_t fill = 0;
    audio_out_stats(&ur, &dr, &fill);
    if (ur != g_underruns_seen) {
        double mx = 0, lag = 0, over_work = 0, over_wake = 0, over_wake_max = 0, work_sum = 0, cpu_sum = 0;
        int n_over = 0;
        double field_ms = (double)g_frame_cyc / CPU_HZ * 1000.0;
        for (int i = 0; i < 64; i++) {
            work_sum += g_recent[i];
            cpu_sum += g_cpu_recent[i];
            if (g_recent[i] > mx) mx = g_recent[i];
            if (g_lag_recent[i] > lag) lag = g_lag_recent[i];
            if (g_recent[i] > field_ms) { n_over++; over_work += g_recent[i] - field_ms; }
            over_wake += g_over_recent[i];
            if (g_over_recent[i] > over_wake_max) over_wake_max = g_over_recent[i];
        }
        audio_out_detail od;
        audio_out_info(&od);
        fprintf(stderr, "[audio] underrun %llu at vblank %llu (host %.3f s): longest emulation interval of the last "
                        "64 vblanks %.1f ms, emulation up to %.1f ms behind real time; target latency now %.0f ms "
                        "| %d of 64 intervals over a field (%.1f ms over in all), pacing waits %.1f ms late in all "
                        "(max %.2f); emulation thread CPU %.0f ms of %.0f ms work (%.0f%%; GPU waits lower it, "
                        "far lower: the host did not schedule it)\n",
                (unsigned long long)ur, (unsigned long long)g_vblanks, (double)now.QuadPart / (double)g_qpf.QuadPart,
                mx, lag, od.target_ms, n_over, over_work, over_wake, over_wake_max, cpu_sum, work_sum,
                work_sum > 0 ? 100.0 * cpu_sum / work_sum : 0.0);
        g_underruns_seen = ur;
    }
}
#endif

#ifdef _WIN32
/* Wait until the QPC time `until`: a high-resolution waitable timer for all
 * but the last few ms, then a spin.  Sleep(ms) truncated to whole
 * milliseconds and woke up to a scheduler tick late (more when the timer
 * resolution request is not honoured, e.g. Windows 11 with the window in
 * the background), and each late wake-up became lag the next frames had to
 * make up. */
static void wait_until(int64_t until) {
    static HANDLE timer;
    static int tried;
    if (!tried) {
        tried = 1;
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
        timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
    }
    /* the last pace_spin ms (hostopt.h, default 4) awake: a core idle for
     * most of the field clocks down, and with the GPU render overlapped
     * (pvr_display.c) a few frames a second then ran 2-3x slower on a
     * quiet machine (graveyard: 22 such frames in 30 s at 1 ms, 4 at 4 ms,
     * none at 8 ms) */
    int spin_ms = g_hostopt.pace_spin < 1 ? 1 : g_hostopt.pace_spin;
    const int64_t spin = g_qpf.QuadPart / 1000 * spin_ms;
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    int64_t left = until - t.QuadPart;
    if (g_pace_sleep) {   /* ILLBLEED_PACE_SLEEP=1: the old Sleep(ms), for A/B tests */
        DWORD ms = (DWORD)(left * 1000 / g_qpf.QuadPart);
        if (left > 0 && ms) Sleep(ms);
        return;
    }
    if (left > spin + spin / 2) {
        int64_t ticks100ns = (left - spin) * 10000000 / g_qpf.QuadPart;
        LARGE_INTEGER due;
        due.QuadPart = -ticks100ns;   /* relative */
        if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, INFINITE);
        else Sleep((DWORD)(ticks100ns / 10000));
    }
    /* a plain spin: SwitchToThread here could hand the core to another
     * thread for a whole time slice on a loaded host (review 4 B-7).  Four
     * headless one-minute runs of each, interleaved (title and attract,
     * 3,700 vblanks, below-normal priority on a busy PC):
     * the worst wake-up was at most 0.57 ms spinning, up to 13 ms with
     * SwitchToThread and 41 ms with Sleep(0); on the quiet runs all three
     * were within 0.06 ms. */
    for (;;) {
        QueryPerformanceCounter(&t);
        if (t.QuadPart >= until) break;
        YieldProcessor();
    }
}
#else
/* Wait until host tick `until`: a sleep for all but the last pace_spin ms,
 * then a spin, as wait_until above does on Windows */
static void px_wait_until(int64_t until) {
    int spin_ms = g_hostopt.pace_spin < 1 ? 1 : g_hostopt.pace_spin;
    int64_t freq = host_tick_freq();
    int64_t spin = freq / 1000 * spin_ms;
    int64_t left = until - host_ticks();
    if (left > spin + spin / 2) host_sleep_ms((uint32_t)((left - spin) * 1000 / freq));
    while (host_ticks() < until) {}
}
#endif

#ifdef _WIN32
/* sync to display: the lock for this vblank from the display clock's last
 * sample (no system call); logged and handed to the audio output on change */
static void lock_update(double guest_hz) {
    double hz, period;
    int64_t vb;
    int src = DM_CLOCK_NONE;
    int ok = dclock_get(&hz, &vb, &period, &src);
    if (ok >= 0) {
        g_dc_hz = hz;
        g_dc_vb = vb;
        g_dc_period = period;
        g_dc_ok = ok;
        g_dc_src = src;
    }
    int k = 0;
    double r = dm_display_lock(guest_hz, g_dc_hz, DM_LOCK_TOL, &k);
    int phase = r > 0.0 && g_dc_ok && g_dc_period > 0.0;
    if (r > 0.0) {
        /* with the compositor's measured period the rate is the true one
         * (QueryDisplayConfig's rational can be off by some ppm) */
        if (phase) r = ((double)g_qpf.QuadPart / g_dc_period) / ((double)k * guest_hz);
        if (fabs(r - 1.0) > DM_LOCK_TOL) { r = 0.0; k = 0; phase = 0; }
    }
    int changed = (r > 0.0) != (g_lock_ratio > 0.0) || k != g_lock_k || phase != g_lock_phase ||
                  (r > 0.0 && (fabs(g_dc_hz - g_lock_hz) > 0.01 || fabs(guest_hz - g_lock_guest) > 0.001 ||
                               g_dc_src != g_lock_src));
    g_lock_ratio = r;
    g_lock_k = k;
    g_lock_phase = phase;
    if (!changed) return;
    g_lock_hz = g_dc_hz;
    g_lock_guest = guest_hz;
    g_lock_src = g_dc_src;
    audio_out_set_speed(r > 0.0 ? r : 1.0);
    if (r > 0.0)
        fprintf(stderr, "[spg] sync to display: the %.3f Hz field paced at %d refresh%s of the %.3f Hz display (the game "
                        "%+.3f%% fast, audio resampled to match), %s\n", guest_hz, k, k == 1 ? "" : "es", g_dc_hz,
                (r - 1.0) * 100.0,
                phase ? dm_clock_source_text(g_dc_src == DM_CLOCK_VIRTUAL ? DM_CLOCK_VIRTUAL : DM_CLOCK_PHASE)
                      : dm_clock_source_text(g_dc_src == DM_CLOCK_PHASE || g_dc_src == DM_CLOCK_VIRTUAL
                                                 ? DM_CLOCK_RATE_UNMEASURED : g_dc_src));
    else if (g_dc_hz > 0.0)
        fprintf(stderr, "[spg] sync to display: off (the %.3f Hz display is not within %.1f%% of a multiple of the %.3f Hz "
                        "field: paced at the field rate, so motion judders; 59.94 / 60 Hz or G-Sync/FreeSync give the "
                        "smoothest motion)\n", g_dc_hz, DM_LOCK_TOL * 100.0, guest_hz);
    else fprintf(stderr, "[spg] sync to display: off (no display rate)\n");
}
#endif

void sampler_reset(void);   /* sampler.c */
static uint64_t g_exit_after, g_vb_local;   /* ILLBLEED_EXIT_AFTER_VBLANKS: exit after that many vblanks of this process */

static void pace_and_stats(sh4_ctx *c) {
    sample_pr(c->pr);
    if (g_exit_after && ++g_vb_local >= g_exit_after) {
        fprintf(stderr, "[spg] exit after %llu vblanks (ILLBLEED_EXIT_AFTER_VBLANKS)\n", (unsigned long long)g_vb_local);
        fflush(NULL);
        exit(0);
    }
#ifdef _WIN32
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    stallwatch_work_end();
    profile_interval(now);
    if (!g_fast && !g_ff) {
        /* absolute schedule: vblank k is due at g_pace_t0 + the sum of the
         * field periods since (a field period change does not move the
         * vblanks already due) */
        double field_s = (double)g_frame_cyc / CPU_HZ;
        lock_update(1.0 / field_s);
        if (g_lock_ratio > 0.0) field_s /= g_lock_ratio;   /* sync to display: k refreshes a field */
        g_pace_due += field_s;
        double actual = (double)(now.QuadPart - g_pace_t0.QuadPart) / (double)g_qpf.QuadPart;
        if (g_rebase_next) {
            /* first vblank after a state load: the loaded frame's own host
             * work (texture refill, uploads) is not a debt to make up */
            g_rebase_next = 0;
            g_pace_due = actual;
        }
        if (g_lock_phase) {
            /* pull the due time towards g_phase_ms after a display vblank */
            const double qf = (double)g_qpf.QuadPart;
            double due_t = (double)g_pace_t0.QuadPart + g_pace_due * qf;
            double e = 0.0;
            g_pace_due += dm_phase_correct(due_t, (double)g_dc_vb, g_dc_period, g_phase_ms * 1e-3 * qf, PHASE_GAIN,
                                           PHASE_STEP_MS * 1e-3 * qf, &e) / qf;
            double ae = fabs(e) / qf * 1000.0;
            g_ph_sum += ae;
            if (ae > g_ph_max) g_ph_max = ae;
            g_ph_n++;
        }
        g_lag_ms = actual > g_pace_due ? (actual - g_pace_due) * 1000.0 : 0.0;
        g_last_wait_ms = 0.0;
        if (g_pace_due > actual) {
            wait_until(g_pace_t0.QuadPart + (int64_t)(g_pace_due * (double)g_qpf.QuadPart));
            LARGE_INTEGER w;
            QueryPerformanceCounter(&w);
            g_last_wait_ms = (double)(w.QuadPart - now.QuadPart) * 1000.0 / (double)g_qpf.QuadPart;
            double over = (double)(w.QuadPart - g_pace_t0.QuadPart) / (double)g_qpf.QuadPart - g_pace_due;
            g_over_recent[g_vblanks & 63] = over * 1000.0;
            g_over_sum += over * 1000.0;
            if (over * 1000.0 > g_over_max) g_over_max = over * 1000.0;
            g_over_n++;
        } else {
            g_over_recent[g_vblanks & 63] = 0.0;
            if (actual - g_pace_due > 0.25) {
                /* we fell behind (slow host or a long stall): don't try to catch up */
                if (g_stall_log > 0)
                    fprintf(stderr, "[stall] vblank %llu: %.0f ms behind real time, pacing restarts (that much guest "
                                    "audio is late for good)\n", (unsigned long long)g_vblanks,
                            (actual - g_pace_due) * 1000.0);
                g_pace_t0 = now;
                g_pace_due = 0.0;
            }
        }
    }
    {
        LARGE_INTEGER w;
        QueryPerformanceCounter(&w);
        /* between the work's end and its restart, outside every interval: this
         * vblank's [disc] / [stall] / [stallwatch] / underrun lines and the frame
         * log (profile_interval); the pacing wait (and how late it woke) is not in it */
        double between = (double)(w.QuadPart - now.QuadPart) * 1000.0 / (double)g_qpf.QuadPart - g_last_wait_ms;
        if (between > g_between_max) { g_between_max = between; g_between_vb = g_vblanks; }
        g_work_t0 = w.QuadPart;
        fl_work_start();
        ku_now(&g_ku_k0, &g_ku_u0);
        if (!proc_mem(&g_ku_pf0, NULL)) g_ku_pf0 = 0;
        stallwatch_work_begin(w.QuadPart);
    }
    double el = (double)(now.QuadPart - g_stat_t0.QuadPart) / (double)g_qpf.QuadPart;
    if (el >= 5.0) {
        int64_t t_stats = hostprof_ticks();   /* this block is inside the next interval's work: its own part */
        uint64_t irq[SH4_IRQ_COUNT], ch2, g2, lists;
        sh4rt_irq_stats(irq);
        dma_stats(&ch2, &g2, &lists);
        fprintf(stderr,
                "[spg] %.1f vblank/s (host), guest %.1f MHz, vblanks=%llu renders=%llu "
                "ta_lists=%llu ch2=%llu g2=%llu | delivered IRL=%llu TMU0=%llu TMU1=%llu "
                "TMU2=%llu | SR=0x%08X ISTNRM=0x%08X | PR samples:",
                (double)(g_vblanks - g_stat_v0) / el,
                (double)(c->cycles - g_stat_cyc0) / el / 1e6, (unsigned long long)g_vblanks,
                (unsigned long long)g_renders, (unsigned long long)lists,
                (unsigned long long)ch2, (unsigned long long)g2,
                (unsigned long long)irq[SH4_IRQ_IRL], (unsigned long long)irq[SH4_IRQ_TMU0],
                (unsigned long long)irq[SH4_IRQ_TMU1], (unsigned long long)irq[SH4_IRQ_TMU2],
                sh4_get_sr(c), holly_status(0));
        for (int k = 0; k < 4; k++) {   /* most frequent PRs seen at vblank-in */
            int best = -1;
            for (int i = 0; i < PR_SLOTS; i++)
                if (g_pr_n[i] && (best < 0 || g_pr_n[i] > g_pr_n[best])) best = i;
            if (best < 0) break;
            fprintf(stderr, " %08X x%u", g_pr_v[best], g_pr_n[best]);
            g_pr_n[best] = 0;
        }
        {
            const double *p = g_stall_max_part;
            double rest = rest_of(p, g_stall_max);
            fprintf(stderr, " | longest interval %.1f ms at vblank %llu (render %.1f, disc %.1f, aica %.1f, vblank %.1f, "
                            "pad %.1f, statistics lines %.1f, SH-4 and the rest %.1f; ran %.0f%%, kernel %.0f user %.0f ms, "
                            "%u page faults)",
                    g_stall_max, (unsigned long long)g_stall_max_vb, p[HOSTPROF_RENDER], p[HOSTPROF_GD], p[HOSTPROF_AICA],
                    p[HOSTPROF_VBLANK], p[HOSTPROF_INPUT], p[HOSTPROF_LOG], rest, g_stall_max_run, g_stall_max_kern,
                    g_stall_max_user, g_stall_max_pf);
        }
        {   /* memory: the working set and the page faults of the period (hard ones from the stall watch) */
            uint32_t pf = 0, hard = 0;
            double ws = 0;
            if (proc_mem(&pf, &ws)) {
                int hh = stallwatch_hard_faults(&hard);
                fprintf(stderr, " | memory: working set %.0f MB, page faults +%u", ws, g_mem_have ? pf - g_mem_pf0 : 0u);
                if (hh && g_mem_hard_have) fprintf(stderr, " (hard +%u)", hard - g_mem_hard0);
                g_mem_pf0 = pf;
                g_mem_hard0 = hard;
                g_mem_hard_have = hh;
                g_mem_have = 1;
            }
        }
        {   /* the stderr write-outs (logfile.c: the flush thread holds the stream lock meanwhile) and the time between intervals */
            unsigned sl = 0;
            double fl = sh4rt_log_flush_take(&sl);
            if (fl > g_flush_max) g_flush_max = fl;
            fprintf(stderr, " | longest stderr write-out %.1f ms (%u of 20 ms or more) | between intervals at most %.1f ms "
                            "(vblank %llu)", g_flush_max, g_flush_slow + sl, g_between_max, (unsigned long long)g_between_vb);
            g_flush_max = 0;
            g_flush_slow = 0;
            g_between_max = 0;
        }
        fprintf(stderr, " | pacing waits %u, late %.2f ms on average, %.2f at most", g_over_n,
                g_over_n ? g_over_sum / g_over_n : 0.0, g_over_max);
        if (g_lock_ratio > 0.0)
            fprintf(stderr, " | display %.3f Hz x%d%s", g_lock_hz, g_lock_k, g_lock_phase ? "" : " (rate only)");
        if (g_ph_n)
            fprintf(stderr, ", phase off by %.2f ms on average, %.2f at most", g_ph_sum / g_ph_n, g_ph_max);
        fputc('\n', stderr);
        g_ph_sum = g_ph_max = 0;
        g_ph_n = 0;
        g_over_sum = g_over_max = 0;
        g_over_n = 0;
        g_stall_max = 0;
        memset(g_pr_n, 0, sizeof g_pr_n);
        g_stat_t0 = now;
        g_stat_v0 = g_vblanks;
        g_stat_cyc0 = c->cycles;
        hostprof_add(HOSTPROF_LOG, hostprof_ticks() - t_stats);
    }
#else
    (void)c;
    if (!g_fast && !g_ff) {
        int64_t now = host_ticks();
        double freq = (double)host_tick_freq();
        if (!g_px_t0) g_px_t0 = now;
        g_px_due += (double)g_frame_cyc / CPU_HZ;
        double actual = (double)(now - g_px_t0) / freq;
        if (g_px_rebase) {   /* after a state load or a pause: no debt to make up */
            g_px_rebase = 0;
            g_px_due = actual;
        }
        if (g_px_due > actual) {
            px_wait_until(g_px_t0 + (int64_t)(g_px_due * freq));
        } else if (actual - g_px_due > 0.25) {   /* fell behind: don't try to catch up */
            g_px_t0 = now;
            g_px_due = 0.0;
        }
    }
#endif
}

static void spg_event(sh4_ctx *c, void *user) {
    (void)user;
    uint64_t t = g_ev_spg_when;
    uint32_t line = line_of(t);
    if (line == vblank_in_line()) {
        holly_raise(c, 0, 3);
        g_vblanks++;
        int64_t tv = hostprof_ticks();
        g_in_vblank = 1;
        pvr_vblank(c, (int)(field_of(t) & 1));
        g_in_vblank = 0;   /* scan-out, window, dumps (pvr_display.c) */
        hostprof_add(HOSTPROF_VBLANK, hostprof_ticks() - tv);
        pace_and_stats(c);
    }
    if (line == vblank_out_line()) holly_raise(c, 0, 4);
    if (next_hblank_event(t - 1) == t) holly_raise(c, 0, 5);
    spg_schedule(c, t);
}

/* Render-done, ISTNRM bits 1 (ISP), 2 (TSP) and 0 (video).  Every game but
 * Illbleed (fix item 11, probe discs 7 and 9): at the console's times for the
 * scene, pvr_ta_render_times: bit 1 when the ISP is done, bits 2 and 0 when
 * the TSP is (the console's polls see them within ~70 cycles of each other,
 * either first), one event rescheduled through the stages.
 * Illbleed, and a state from a build without the stage: all three at once
 * after the fixed RENDER_DONE_DELAY, as released.  g_rd_stage: what the next
 * render event raises (0: all three); g_rd_tsp: the cycle of bit 2. */
static uint32_t g_rd_stage;
static uint64_t g_rd_tsp;
/* a STARTRENDER without a new list (TA_LIST_INIT) renders the stored one
 * again: the same times (not in save states: recomputed after a load) */
static int g_rd_have, g_rd_newlist;
static uint32_t g_rd_isp, g_rd_tsp_rel;
static void render_done(sh4_ctx *c, void *user) {
    (void)user;
    switch (g_rd_stage) {
    case 1:
        holly_raise(c, 0, 1);   /* ISP done */
        g_rd_stage = 2;
        sh4rt_event_schedule(c, g_ev_render, g_rd_tsp > c->cycles ? g_rd_tsp : c->cycles);
        return;
    case 2:
        holly_raise(c, 0, 2);   /* TSP done */
        holly_raise(c, 0, 0);   /* video done */
        g_rd_stage = 0;
        return;
    }
    holly_raise(c, 0, 2);   /* TSP done */
    holly_raise(c, 0, 1);   /* ISP done */
    holly_raise(c, 0, 0);   /* video done */
}

static uint32_t spg_status(sh4_ctx *c) {
    uint64_t t = c->cycles;
    uint32_t line = line_of(t);
    uint32_t px = 0;
    if (t >= g_origin) {
        uint64_t s = line_off(line), len = line_off(line + 1) - s;
        px = (uint32_t)(((t - g_origin) % g_frame_cyc - s) * (g_hcount + 1) / len);
    }
    uint32_t vb = reg(SPG_VBLANK, 0x00150104u), hb = reg(SPG_HBLANK, 0x007E0345u);
    uint32_t vbstart = vb & 0x3FFu, vbend = (vb >> 16) & 0x3FFu;
    uint32_t hbstart = hb & 0x3FFu, hbend = (hb >> 16) & 0x3FFu;
    int vsync = vbstart <= vbend ? (line >= vbstart && line < vbend)
                                 : (line >= vbstart || line < vbend);
    int hblank = hbstart <= hbend ? (px >= hbstart && px < hbend) : (px >= hbstart || px < hbend);
    uint32_t v = line & 0x3FFu;
    if (g_interlace && (field_of(t) & 1)) v |= 1u << 10;
    if (vsync || hblank) v |= 1u << 11;
    if (hblank) v |= 1u << 12;
    if (vsync) v |= 1u << 13;
    return v;
}

static int pvr_read(void *u, sh4_ctx *c, uint32_t a, int size, uint32_t *v) {
    (void)u; (void)size;
    switch (a) {
    case PVR_ID:       *v = 0x17FD11DBu; return 1;
    case PVR_REVISION: *v = 0x00000011u; return 1;
    case SPG_STATUS:   *v = spg_status(c); return 1;
    case TA_LIST_INIT: *v = 0; return 1;      /* self-clearing */
    case TA_ITP_CURRENT:   /* every game but Illbleed and D2: advances as the TA stores parameters (fix item 10) */
        /* D2: TA_ISP_BASE as before.  Its widescreen culls a wider view, so the
         * parameters it sends differ between aspects; Kamui places the background
         * polygon at this address and the game must not see the aspect */
        if (game_ops()->hw.released_model || game_ops()->hw.ta_follows_aspect) return 0;
        {   /* not past TA_ISP_LIMIT: ours counts triangles the console's TA may cull */
            uint64_t at = (uint64_t)sh4rt_reg_get(TA_ITP_CURRENT) + pvr_ta_param_bytes(), lim = sh4rt_reg_get(TA_ISP_LIMIT);
            if (lim > sh4rt_reg_get(TA_ITP_CURRENT) && at > lim) at = lim;
            *v = (uint32_t)at & 0x00FFFFFCu;
        }
        return 1;
    }
    return 0;
}

/* TA_NEXT_OPB after TA_LIST_INIT, every game but Illbleed (probe discs 7-9,
 * fix item 10): the console reads it as a word address, TA_NEXT_OPB_INIT >> 2;
 * with TA_ALLOC_CTRL bit 20 (blocks allocated downwards) one object pointer
 * block lower, (init - 64) >> 2 with 16-word blocks.  The block taken is the
 * first list's with a block size (its size here; only 16 words is measured).
 * Illbleed keeps the byte address it was released with. */
static uint32_t next_opb_at_init(void) {
    uint32_t init = sh4rt_reg_get(TA_NEXT_OPB_INIT);
    if (game_ops()->hw.released_model) return init;
    uint32_t alloc = sh4rt_reg_get(TA_ALLOC_CTRL);
    if (alloc & (1u << 20)) {
        uint32_t blk = 64;
        for (int l = 0; l < 5; l++) {
            uint32_t sz = (alloc >> (4 * l)) & 3;
            if (sz) { blk = 32u << (sz - 1); break; }
        }
        init -= blk;
    }
    return (init >> 2) & 0x003FFFFFu;
}

static int pvr_write(void *u, sh4_ctx *c, uint32_t a, uint32_t v, int size) {
    (void)u; (void)size;
    switch (a) {
    case PVR_STARTRENDER:
        g_renders++;
        if (game_ops()->hw.released_model) {
            g_rd_stage = 0;
            pvr_start_render(c);   /* draws the TA's list into VRAM (pvr_display.c) */
            sh4rt_event_schedule(c, g_ev_render, c->cycles + RENDER_DONE_DELAY);
        } else {   /* the console's times for this list (before the render takes it) */
            const uint32_t clip = sh4rt_reg_get(TA_GLOB_TILE_CLIP);
            const uint64_t t0 = c->cycles;
            if (g_rd_newlist || !g_rd_have)
                pvr_ta_render_times((clip & 0x3Fu) + 1, ((clip >> 16) & 0xFu) + 1, !game_ops()->hw.ta_follows_aspect, &g_rd_isp,
                                    &g_rd_tsp_rel);
            g_rd_have = 1;
            g_rd_newlist = 0;
            const uint32_t t_isp = g_rd_isp, t_tsp = g_rd_tsp_rel;
            pvr_start_render(c);
            g_rd_stage = 1;
            g_rd_tsp = t0 + t_tsp;
            sh4rt_event_schedule(c, g_ev_render, t0 + t_isp);
        }
        return 1;
    case FB_R_CTRL: case SPG_CONTROL: case SPG_LOAD:
        sh4rt_reg_set(a, v);
        spg_recompute(c);
        return 1;
    case SPG_HBLANK_INT: case SPG_VBLANK_INT:
        sh4rt_reg_set(a, v);
        sh4rt_event_cancel(c, g_ev_spg);
        spg_schedule(c, c->cycles);
        return 1;
    case SPG_VBLANK: case SPG_HBLANK:
        sh4rt_reg_set(a, v);
        return 1;
    case TA_LIST_INIT:
        /* starting a list resets the TA's allocation pointers; Kamui reads
         * TA_ITP_CURRENT back for the background polygon */
        if (v & 0x80000000u) {
            ta_list_reset();
            pvr_ta_param_reset();
            g_rd_newlist = 1;
            sh4rt_reg_set(TA_NEXT_OPB, next_opb_at_init());
            sh4rt_reg_set(TA_ITP_CURRENT, sh4rt_reg_get(TA_ISP_BASE));
        }
        return 1;
    }
    return 0;
}

void spg_init(sh4_ctx *c) {
    const char *fast = getenv("ILLBLEED_FAST");
    g_fast = fast && fast[0] && fast[0] != '0';
#ifdef _WIN32
    const char *sl = getenv("ILLBLEED_STALL_LOG");
    g_stall_log = sl ? atof(sl) : 0.0;
    const char *ds = getenv("ILLBLEED_DISC_SLOW_MS");
    if (ds && *ds) g_disc_slow = atof(ds);
    stallwatch_init();
    const char *ps = getenv("ILLBLEED_PACE_SLEEP");
    g_pace_sleep = ps && ps[0] == '1';
    const char *fl = getenv("ILLBLEED_FRAME_LOG");
    if (fl && fl[0]) {
        g_frame_log = fopen(fl, "w");
        if (g_frame_log)
            fprintf(g_frame_log, "vblank,work,sh4,render,rlist,gpu,aica,gd,vblank_ms,wait,interval,lag,underruns,"
                                 "run,others,own,tex,up,pipe,calib,cpu,sib,pad,gpu_time,qpc_ms\n");
        const char *cal = getenv("ILLBLEED_FRAME_LOG_CALIB");
        g_fl_calib = cal && cal[0] == '1';
    }
    const char *ff = getenv("ILLBLEED_FRAME_STATS_FROM");
    g_sum_v0 = ff ? strtoull(ff, NULL, 10) : 0;
    const char *ev = getenv("ILLBLEED_EXIT_AFTER_VBLANKS");
    g_exit_after = ev ? strtoull(ev, NULL, 10) : 0;
    atexit(frame_summary);
    timeBeginPeriod(1);
    QueryPerformanceFrequency(&g_qpf);
    QueryPerformanceCounter(&g_pace_t0);
    g_stat_t0 = g_pace_t0;
    const char *ph = getenv("ILLBLEED_PACE_PHASE_MS");
    if (ph && ph[0]) g_phase_ms = atof(ph);
    if (!g_fast) dclock_start();   /* sync to display */
#else
    const char *ev = getenv("ILLBLEED_EXIT_AFTER_VBLANKS");
    g_exit_after = ev ? strtoull(ev, NULL, 10) : 0;
#endif
    /* power-on values of registers the SDK reads back (as Flycast/real HW) */
    static const uint32_t resets[][2] = {
        {0x005F689Cu, 0x0000000Bu},   /* SB_SBREV */
        {0x005F8008u, 0x00000007u},   /* SOFTRESET */
        {0x005F8044u, 0x0000000Du},   /* FB_R_CTRL */
        {0x005F805Cu, 0x2813BE7Fu},   /* FB_R_SIZE */
        {0x005F8098u, 0x00402000u},   /* ISP_FEED_CFG */
        {0x005F80A0u, 0x00000020u},   /* SDRAM_REFRESH */
        {0x005F80A4u, 0x0000001Fu},   /* SDRAM_ARB_CFG */
        {0x005F80A8u, 0x15F28997u},   /* SDRAM_CFG */
        {0x005F80ECu, 0x0000009Du},   /* VO_STARTX */
        {0x005F80F0u, 0x00150015u},   /* VO_STARTY */
    };
    for (size_t i = 0; i < sizeof resets / sizeof resets[0]; i++)
        if (!sh4rt_reg_get(resets[i][0])) sh4rt_reg_set(resets[i][0], resets[i][1]);
    /* Every game but Illbleed (D2, the probe discs): the console's PowerVR
     * registers as the boot ROM leaves them (read on
     * a console before anything wrote them: probe discs 6, 8, 9; findings
     * hardware-probes.md).  D2 never writes PT_ALPHA_REF (0xFF on the console:
     * only alpha-255 texels of a punch-through texture pass; with 0 every
     * texel passed and cut-outs with partial alpha had solid fringes), nor
     * HALF_OFFSET.  Not for Illbleed: STILLBLEED is maintenance-only and its
     * golden hashes (the pvr area) stay as released; it writes PT_ALPHA_REF
     * itself.  The hardware oracle's probe discs (tools/dc_timing_probe) run as
     * an unknown game and check these against the console. */
    if (!game_ops()->hw.released_model) {
        static const uint32_t console[][2] = {
            {0x005F8030u, 0x00000101u},   /* SPAN_SORT_CFG */
            {0x005F8074u, 0x00000001u},   /* FPU_SHAD_SCALE */
            {0x005F8078u, 0x3F800000u},   /* FPU_CULL_VAL (1.0) */
            {0x005F807Cu, 0x0027DF77u},   /* FPU_PARAM_CFG */
            {0x005F8080u, 0x00000007u},   /* HALF_OFFSET */
            {0x005F8088u, 0x38D1B710u},   /* ISP_BACKGND_D */
            {0x005F808Cu, 0x01000000u},   /* ISP_BACKGND_T */
            {0x005F8098u, 0x00800408u},   /* ISP_FEED_CFG */
            {0x005F80B0u, 0x007F7F7Fu},   /* FOG_COL_RAM */
            {0x005F80B4u, 0x007F7F7Fu},   /* FOG_COL_VERT */
            {0x005F80B8u, 0x0000FF07u},   /* FOG_DENSITY */
            {0x005F80BCu, 0xFFFFFFFFu},   /* FOG_CLAMP_MAX */
            {0x005F80C0u, 0xFF000000u},   /* FOG_CLAMP_MIN */
            {0x005F80F4u, 0x00000400u},   /* SCALER_CTL */
            {0x005F8118u, 0x00008040u},   /* Y_COEFF */
            {0x005F811Cu, 0x000000FFu},   /* PT_ALPHA_REF */
            {0x005F813Cu, 0x000E0013u},   /* TA_GLOB_TILE_CLIP */
            {0x005F8140u, 0x00100203u},   /* TA_ALLOC_CTRL */
        };
        for (size_t i = 0; i < sizeof console / sizeof console[0]; i++) sh4rt_reg_set(console[i][0], console[i][1]);
    }
    g_ev_spg = sh4rt_event_new(spg_event, NULL, "spg");
    g_ev_render = sh4rt_event_new(render_done, NULL, "render");
    sh4rt_mmio_register(PVR_ID, 0x200u, pvr_read, pvr_write, NULL);
    spg_recompute(c);
    pvr_init(c);
    if (g_fast) fprintf(stderr, "[spg] ILLBLEED_FAST: no real-time pacing\n");
}

/* ---- save states (savestate.c) ---- */
#include "savestate.h"
void spg_state_io(sh4_ctx *c, ss_io *io) {
    SS_VAR(io, g_origin);
    SS_VAR(io, g_field0);
    SS_VAR(io, g_line_cyc);
    SS_VAR(io, g_frame_cyc);
    SS_VAR(io, g_lines);
    SS_VAR(io, g_hcount);
    SS_VAR(io, g_interlace);
    SS_VAR(io, g_ev_spg_when);
    SS_VAR(io, g_vblanks);
    SS_VAR(io, g_renders);
    /* an optional tail (savestate.h ss_left): the render-done stage, written
     * for every game but Illbleed (its states stay as released); a state
     * without it raises all three bits at the pending render event */
    if (ss_loading(io) ? ss_left(io) >= sizeof g_rd_stage + sizeof g_rd_tsp : !game_ops()->hw.released_model) {
        SS_VAR(io, g_rd_stage);
        SS_VAR(io, g_rd_tsp);
        if (g_rd_stage > 2) g_rd_stage = 0;
    } else if (ss_loading(io)) g_rd_stage = 0;
    if (ss_loading(io)) g_rd_have = 0;   /* the next render computes its times */
    /* a state from a build with another clock (v0.6.0 and older: 200 MHz,
     * whole-cycle lines, or ILLBLEED_CPU_HZ): re-derive the field length
     * for this clock, keeping the current field and line (the SCHED section,
     * loaded before this one, then gets a rescheduled SPG event).  Same
     * clock: nothing changes. */
    if (ss_loading(io)) spg_recompute(c);
#ifdef _WIN32
    if (ss_loading(io)) {   /* real-time pacing and stats restart from here */
        QueryPerformanceCounter(&g_pace_t0);
        g_pace_due = 0.0;
        g_rebase_next = 1;
        sampler_reset();   /* sampler.c: profile what runs after the load */
        g_work_t0 = 0;   /* the load is not an emulation stall */
        stallwatch_work_end();
        g_stat_t0 = g_pace_t0;
        g_stat_v0 = g_vblanks;
        g_stat_cyc0 = c->cycles;
    }
#else
    (void)c;
    if (ss_loading(io)) g_px_rebase = 1;
#endif
}

void spg_pace_rebase(void) {
#ifdef _WIN32
    g_rebase_next = 1;   /* the paused time is not a debt to make up */
    g_work_t0 = 0;       /* nor an emulation stall */
    stallwatch_work_end();
#else
    g_px_rebase = 1;
#endif
}

/* fast-forward (d2_game.c): the guest runs unpaced; guest state is the same as
 * paced (pacing only waits).  Off again: pacing restarts from now. */
void spg_set_fast_forward(int on) {
    if (g_ff && !on) spg_pace_rebase();
    g_ff = on ? 1 : 0;
}
int spg_fast_forward(void) { return g_ff; }

/* sh4rt.h (framepace.c) */
uint64_t spg_field_cycles(void) { return g_frame_cyc; }
uint64_t spg_vblank_in_before(uint64_t t) {
    if (!g_frame_cyc) return t;
    uint64_t s = field_start(t) + line_off(vblank_in_line());
    while (s > t && s >= g_frame_cyc) s -= g_frame_cyc;
    return s;
}
