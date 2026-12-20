/* Display modes (display_modes.c): windowed / borderless / exclusive
 * fullscreen, the display-mode list of a monitor, the automatic internal
 * resolution and the anti-aliasing names.
 *
 * The decisions are plain functions over a small state and a table of
 * operations (dm_ops), so tests drive them with fake operations
 * (runtime/tests/test_display.c); pvr_display.c supplies the Win32 ones
 * (ChangeDisplaySettingsExW, window styles, EnumDisplaySettingsExW).
 *
 * Exclusive fullscreen = a display mode change of the window's monitor with
 * CDS_FULLSCREEN (a temporary mode: Windows does not store it) plus a popup
 * window covering that monitor.  Virtual super resolutions (NVIDIA DSR,
 * AMD VSR) are ordinary entries of the mode list, so they work the same
 * way: the driver renders the large mode and scales it to the panel.  The
 * desktop mode comes back on leaving exclusive mode, on alt-tab (another
 * program, not a window of this process, keeps the focus for
 * DM_DEACTIVATE_DELAY_MS: the window is minimised; activating it applies the
 * mode again), at exit and from the
 * unhandled-exception filter. */
#ifndef DISPLAY_H
#define DISPLAY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { DM_WINDOWED = 0, DM_BORDERLESS = 1, DM_EXCLUSIVE = 2 };
enum { AA_OFF = 0, AA_MSAA2 = 1, AA_MSAA4 = 2, AA_MSAA8 = 3, AA_SSAA2 = 4, AA_COUNT };

extern const char *const dm_mode_names[3];   /* "windowed", "borderless", "exclusive" */
extern const char *const dm_aa_names[AA_COUNT];   /* "off", "msaa2", "msaa4", "msaa8", "ssaa2" */

typedef struct { int w, h, hz; } dm_mode;

/* ---- pure helpers ---- */
/* "1920x1080" -> 1; "desktop" / "0" -> w = h = 0, 1; else 0 */
int dm_parse_res(const char *s, int *w, int *h);
/* sort by width, height, refresh (descending) and drop duplicates; returns the new count */
int dm_sort_unique(dm_mode *m, int n);
/* the refresh rate to use at w x h: `want` if listed (0 = auto: 59 Hz (the
 * usual listing of 59.94) first, then 60, 119/120, 179/180, 239/240 -
 * whole multiples of the game's 59.94 Hz - then the desktop's rate, then
 * the highest); 0 if the resolution is not listed */
int dm_pick_refresh(const dm_mode *m, int n, int w, int h, int want, int desk_hz);
/* the mode for an exclusive request: w x h (0 x 0 = the desktop's
 * resolution) at dm_pick_refresh; an unlisted size falls back to the
 * desktop mode (returned in *out, 0 if even that fails) */
int dm_pick_mode(const dm_mode *m, int n, int w, int h, int hz, const dm_mode *desk, dm_mode *out);
/* the smallest integer scale whose picture (640x480 x scale, `wide` x as
 * wide) covers the output's letterboxed rectangle for a picture of that
 * aspect: height and width at or above it; clamped to 1..max_scale */
int dm_auto_scale(int out_w, int out_h, float wide, int max_scale);
/* integer scaling (D2's "Integer scaling" display option): the largest n in
 * 1..max_scale whose picture (480 x n high, 640 x wide x n wide) fits in the
 * output; 1 if even 1x does not fit */
int dm_integer_scale(int out_w, int out_h, float wide, int max_scale);
/* where the presenter puts a picture of `aspect` (4:3 x the widescreen
 * factor) in an output of cw x ch, centred: as large as fits (integer 0), or
 * 480 x n high with n = dm_integer_scale (integer 1; black around it) */
void dm_present_rect(int cw, int ch, float aspect, int integer, int *dx, int *dy, int *dw, int *dh);
/* the aspect "Auto": the widescreen factor (aspect / (4/3)) of an output of
 * w x h (the window's client area; in fullscreen the monitor's mode),
 * clamped to 4:3 .. 32:9 (1 .. 2.6667).  Within DM_AUTO_SNAP (relative) of
 * 4:3, 16:10, 16:9, 21:9 or 32:9 it is exactly the menu's value for that
 * ratio (1366x768 is 16:9: the same picture as choosing 16:9); otherwise the
 * output's own ratio (3440x1440: 2.3889 / 1.7917).  0 for an unknown size. */
#define DM_AUTO_SNAP 0.005
float dm_auto_wide(int w, int h);
/* Alt+Enter: windowed <-> the last fullscreen mode (*last_fs: DM_BORDERLESS
 * or DM_EXCLUSIVE, updated when leaving fullscreen); returns the new mode */
int dm_toggle(int mode, int *last_fs);
/* a refresh rate (Hz) that shows the game's 59.94 Hz frames evenly: within
 * 0.5 Hz of a whole multiple of 59.94 or 60 (59.94, 60, 119.88, 120, ...).
 * Anything else (50, 75, 100, 144, 165 Hz) repeats frames unevenly: motion
 * judders.  0 for an unknown rate (<= 0). */
int dm_refresh_even(double hz);
/* Sync to display (spg.c pacing; game-agnostic).  The guest's field rate is
 * the game's own (480i and VGA: 59.938 Hz, D2 in play and Illbleed; D2's
 * 263-line boot mode: 59.826 Hz), never exactly the display's.  Paced at its
 * own rate against a 60.000 Hz display with mailbox presentation, one display
 * refresh in 1 / |60 - guest| s repeats a field (59.938 Hz: every 16 s) and,
 * around that moment, work jitter makes hand-overs land on either side of a
 * refresh for seconds (at 59.94 Hz, a 9-minute beat, for minutes): 30 fps
 * content is shown 1 / 3 refreshes
 * instead of 2 / 2, a periodic judder.  When the display runs at k x the
 * guest rate within `tol` (DM_LOCK_TOL), the emulation is paced at the
 * display's rate instead (k refreshes per guest field; the guest runs
 * display / (k x guest) fast, the host audio resampled to match) and phase
 * locked to its vblanks.  dm_display_lock returns that speed ratio and sets
 * *refreshes = k, or 0 (and k = 0) for no lock: an unknown rate, k outside
 * 1..8, or a ratio further than tol from 1 (75 / 144 Hz stay unlocked). */
#define DM_LOCK_TOL 0.005
double dm_display_lock(double guest_hz, double display_hz, double tol, int *refreshes);
/* where t lies relative to the vblank grid vblank + n x period, wrapped into
 * [-period / 2, period / 2): positive = after the nearest vblank (any unit) */
double dm_phase_error(double t, double vblank, double period);
/* the pacing's phase step: the correction to add to a due time `due` so it
 * moves towards `phase` after a vblank of the grid (gain x the error, at most
 * `step` either way; all in one unit); *err (if not NULL) = the error before */
double dm_phase_correct(double due, double vblank, double period, double phase, double gain, double step, double *err);
/* Where sync to display takes its clock from (display_clock.c, decided at
 * each sample).  The compositor's timing (DwmGetCompositionTimingInfo) is
 * the PRIMARY display's clock on Windows 8.1+, whichever monitor the window
 * is on, and exclusive fullscreen bypasses the compositor.  So its vblank
 * times (the phase lock) and its measured rate are used only when the window
 * is on the primary monitor, not in exclusive fullscreen, the rate measured
 * (2 s or more) and within `tol` of the monitor's reported one; otherwise the
 * pacing locks the rate alone, at the monitor's reported exact rate
 * (QueryDisplayConfig), with no phase nudge.  monitor_hz: the window
 * monitor's reported rate (<= 0: none); dwm_hz: the compositor's measured
 * rate (<= 0: not measured or not available). */
enum {
    DM_CLOCK_NONE,             /* no display rate (no window, unknown) */
    DM_CLOCK_PHASE,            /* the compositor's vblanks: rate and phase */
    DM_CLOCK_RATE_SECONDARY,   /* rate only: the window is on a secondary monitor */
    DM_CLOCK_RATE_EXCLUSIVE,   /* rate only: exclusive fullscreen */
    DM_CLOCK_RATE_UNMEASURED,  /* rate only: no measured compositor vblanks (yet) */
    DM_CLOCK_RATE_MISMATCH,    /* rate only: the compositor's rate is not the monitor's */
    DM_CLOCK_VIRTUAL           /* ILLBLEED_DISPLAY_LOCK_HZ: a virtual display, rate and phase */
};
int dm_clock_source(double monitor_hz, int on_primary, int exclusive, double dwm_hz, double tol);
/* the log's words for a source ("phase-locked to the primary display",
 * "rate only: the window is on a secondary monitor", ...) */
const char *dm_clock_source_text(int src);
/* The compositor's measured period (display_clock.c's thread, one step per
 * sample).  The compositor's own period (qpcRefreshPeriod) is rounded to
 * 100 ns, so the period is measured over whole periods between two vblank
 * times DM_MEAS_SPAN_S or more apart.  The measurement belongs to the
 * compositor's clock (the primary display), so it is kept across what does
 * not change that clock: a sample the compositor could not give (a pause, a
 * focus change, the window briefly unusable: held up to DM_MEAS_HOLD_S), a
 * period that wobbles by a tick, odd or backward timestamps (the span starts
 * again, the measured value stays), and the window on a secondary monitor or
 * in exclusive fullscreen for a while (not sampled: dm_clock_source decides
 * whether it is used).  It is dropped only when the compositor's period moves
 * by more than DM_MEAS_SAME (a mode change: 60 -> 59.94 Hz is 0.1%) or after
 * DM_MEAS_HOLD_S without a sample.  0.5.4 dropped it at every one of those
 * events and logged "rate only: no measured vblank times from the compositor
 * (yet)" every few seconds on the owner's 60.002 Hz display. */
#define DM_MEAS_SPAN_S 2.0
#define DM_MEAS_HOLD_S 60.0
#define DM_MEAS_SAME   0.0005
enum { DM_MEAS_NONE, DM_MEAS_FIRST, DM_MEAS_MEASURED, DM_MEAS_ODD, DM_MEAS_BACK, DM_MEAS_MODE, DM_MEAS_EXPIRED };
typedef struct {
    int64_t ref_vb;       /* the span's first vblank (QPC ticks), 0 = none */
    double ref_nominal;   /* the compositor's period then (ticks) */
    double measured;      /* the measured period (ticks), 0 = none */
    int64_t vb;           /* the last vblank time the compositor gave */
    int64_t last_ok;      /* when it last gave one (QPC ticks) */
} dm_meas;
/* one sample at `now` (QPC ticks, f per second): sampled = 0 when no
 * compositor timing was taken (not usable now, or the call failed), else
 * vb / nominal from it.  Returns what happened (DM_MEAS_*: NONE nothing new);
 * m->measured is the period to use (0: none) and m->vb its latest vblank. */
int dm_meas_step(dm_meas *m, int sampled, int64_t vb, double nominal, int64_t now, double f);
/* the display clock (display_clock.c): a background thread samples the
 * window's monitor (display_window_monitor: QueryDisplayConfig's exact rate,
 * primary or not, exclusive fullscreen or not) and the compositor's vblank
 * times (DwmGetCompositionTimingInfo) a few times a second, so the emulation
 * thread never calls into the window manager or the driver.  dclock_get:
 * the monitor's refresh in Hz (0: no window, unknown, or
 * ILLBLEED_DISPLAY_LOCK=0) and, when the source (dm_clock_source, in
 * *source if not NULL) is DM_CLOCK_PHASE, a vblank time and the period
 * measured over 2 s or more in QPC ticks; the Hz is then the measured rate,
 * since Windows can report a 59.94 Hz mode as 60 (returns 1; else 0: rate
 * lock only, at the reported rate; -1: the thread was mid-update, nothing
 * written: keep the last values).  ILLBLEED_DISPLAY_LOCK_HZ=<hz>: a virtual
 * display of that rate whose vblanks start at dclock_start (headless
 * measurement and tests).  Non-Windows hosts: no display clock (0). */
void dclock_start(void);
int dclock_get(double *hz, int64_t *vblank_qpc, double *period_ticks, int *source);
/* Windows' whole-number listing of a rate as Hz: 59 / 119 / 179 / 239 are
 * the NTSC-style 59.94 multiples (60000/1001 x k), anything else as listed */
double dm_refresh_listed(int hz);
/* MSAA sample count of an aa mode (1 for off / ssaa), SSAA factor (1 or 2) */
int dm_aa_samples(int aa);
int dm_aa_ssaa(int aa);
/* the largest supported sample count <= want (supported: bit mask of
 * counts, VkSampleCountFlags); 1 if none */
int dm_clamp_samples(int want, unsigned supported);
/* Whether the Vulkan swapchain tells the driver not to take the display for
 * itself (VK_EXT_full_screen_exclusive DISALLOWED; pvr_vk.c sc_make).  Left
 * alone, the NVIDIA driver makes a window covering its monitor fullscreen
 * exclusive whenever it has the focus (NtGdiDdDDISetVidPnSourceOwner): a
 * borderless window paid 25-60 ms on the emulation thread at every focus
 * change (driver and window-manager locks, ~2160 page faults; the owner's
 * sessions from v0.7.19 on).  Disallowed in windowed and borderless mode;
 * exclusive mode leaves it to the driver.  `env` = ILLBLEED_VK_FSE: "driver"
 * never disallows (as before), "disallow" always does; NULL / other: by mode. */
int dm_fse_disallow(int mode, const char *env);

/* ---- the state machine (tests use fake ops) ---- */
typedef struct {
    void *u;
    /* the monitor the window is on: device name (e.g. \\.\DISPLAY1), its
     * current mode and its rectangle (x0, y0, x1, y1, virtual screen); 0 on failure */
    int (*monitor)(void *u, char *dev, int devcap, dm_mode *cur, int rect[4]);
    /* the registry (desktop) mode of dev, independent of a temporary change */
    int (*desktop_mode)(void *u, const char *dev, dm_mode *out);
    int (*enum_modes)(void *u, const char *dev, dm_mode *out, int cap);
    /* change dev to m with CDS_FULLSCREEN; m == NULL: back to the registry
     * mode.  1 on success */
    int (*set_mode)(void *u, const char *dev, const dm_mode *m);
    /* the window: windowed (restore its saved placement; rect NULL), or a
     * popup covering rect */
    void (*place)(void *u, int kind, const int rect[4]);
    void (*minimize)(void *u);
    void (*log)(void *u, const char *msg);
} dm_ops;

typedef struct {
    int cur;                /* DM_* in effect */
    int changed;            /* the monitor runs our mode (exclusive, not suspended) */
    int suspended;          /* exclusive, deactivated: desktop mode back, window minimised */
    char dev[64];           /* the monitor whose mode we changed */
    dm_mode mode;           /* exclusive: the mode applied */
    int pending;            /* exclusive, another program took the focus: leave at pending_ms + delay */
    double pending_ms;
    int rect[4];            /* borderless / exclusive: the rectangle the window was placed on */
    int unchanged;          /* the last dm_apply found that mode in effect already and did nothing */
} dm_state;

/* how long another program must keep the focus before exclusive mode gives
 * the desktop mode back (a mode switch costs 600-800 ms and the audio) */
#define DM_DEACTIVATE_DELAY_MS 250

/* go to `want` (DM_*) with the exclusive request fs_w x fs_h @ fs_hz (0:
 * desktop / auto); an exclusive mode that cannot be set falls back to
 * borderless (logged).  Returns the mode in effect.
 * Applying what is already in effect (the same kind, on the same monitor
 * rectangle; exclusive: the same mode, not suspended) does nothing at all and
 * sets s->unchanged: re-placing a borderless window over itself left a black
 * screen until alt-tab (v0.7.4 playtest, Enhanced picked while borderless). */
int dm_apply(dm_state *s, const dm_ops *o, int want, int fs_w, int fs_h, int fs_hz);
/* exclusive mode gives the desktop mode back while inactive: active = 1
 * (WM_ACTIVATEAPP TRUE) restores it and cancels a pending deactivation;
 * active = 0 leaves at once (dm_tick uses it) */
void dm_activate(dm_state *s, const dm_ops *o, int active);
/* WM_ACTIVATEAPP FALSE: other_app = the window being activated belongs to
 * another process (lParam's thread).  Inside this process (an overlay, a
 * driver window, a dialog of ours) nothing happens; another program arms a
 * deactivation DM_DEACTIVATE_DELAY_MS later.  `who` names it in the log.
 * Returns 1 if a deactivation is pending. */
int dm_focus_lost(dm_state *s, const dm_ops *o, int other_app, const char *who, double now_ms);
/* every vblank: a pending deactivation is cancelled when the foreground
 * window is ours again, else carried out once the delay is over (returns 1
 * when it left exclusive mode) */
int dm_tick(dm_state *s, const dm_ops *o, int foreground_ours, double now_ms);
/* exit / crash: the desktop mode back (no window changes) */
void dm_restore(dm_state *s, const dm_ops *o);

/* ---- after a state load (pvr_display.c) ----
 * A load drops the GPU pictures, so the first vblanks after it show the
 * native 640x480 framebuffer (a 4:3 flash in widescreen) until the next
 * render.  When a GPU picture was on screen a moment before the load, the
 * window holds that last picture until a GPU picture comes back, at most
 * `cap` vblanks; a native picture that was already showing (a movie) is not
 * held. */
typedef struct { int left, held; } dm_hold;
void dm_hold_start(dm_hold *h, int gpu_recent, int cap);
/* per vblank while a hold may be on: gpu = this vblank's GPU picture slot (-1
 * the native scan-out or none), last = the last GPU picture still presentable
 * (-1 none).  Returns the slot to present (-1: the native picture as usual).
 * *ended: 1 a GPU picture came back, 2 the cap was reached or there was
 * nothing to hold, 0 still holding or no hold. */
int dm_hold_slot(dm_hold *h, int gpu, int last, int *ended);

/* ---- the window's display (pvr_display.c), for the overlay menu ---- */
/* the modes of the window's monitor (sorted, unique), 0 without a window */
int display_list_modes(dm_mode *out, int cap, dm_mode *desktop);
/* apply g_hostopt.display_mode / fullscreen_* at the next vblank */
void display_request_apply(void);
/* Alt+Enter and the menu's Fullscreen switch: windowed <-> last fullscreen
 * mode, saved to illbleed.ini */
void display_toggle_fullscreen(void);
/* what is in effect: DM_*, and the output size (0 x 0 headless) */
int display_current(int *out_w, int *out_h, int *hz);
/* the exact current refresh rate of the monitor the window is on (Hz, e.g.
 * 59.940 or 74.973; QueryDisplayConfig, else the whole-number listing via
 * dm_refresh_listed); 0 headless or unknown */
double display_refresh(void);
/* the window's monitor for the display clock: its exact refresh (as
 * display_refresh), whether it is the primary monitor, and whether exclusive
 * fullscreen is in effect.  0 headless (all outputs 0). */
int display_window_monitor(double *hz, int *primary, int *exclusive);
/* aspect auto (pvr_wide_auto): take the output's aspect now (the client
 * area; before the window and headless ILLBLEED_OUTPUT_SIZE, else the
 * primary display's mode).  Nothing when the aspect is not auto. */
void display_aspect_auto_now(void);
/* `--list-display-modes`: print every monitor's modes (no window, no change) */
int display_print_modes(void);
/* Win32: the 32-bit progressive modes of a display device; its current
 * (registry = 0) or registry (desktop) mode */
int dm_win_enum(const char *dev, dm_mode *out, int cap);
int dm_win_current(const char *dev, int registry, dm_mode *out);
/* Win32: the exact refresh of dev's active display path (QueryDisplayConfig:
 * the target's refresh numerator / denominator); 0 if not found */
int dm_win_refresh(const char *dev, double *hz);

#ifdef __cplusplus
}
#endif
#endif
