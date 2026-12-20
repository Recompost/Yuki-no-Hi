/* Display modes: the decisions of display.h (mode list, refresh choice,
 * automatic internal resolution, Alt+Enter, the exclusive-mode state
 * machine) and the `--list-display-modes` report.  The window itself is
 * pvr_display.c's; it passes the Win32 operations in a dm_ops. */
#include "display.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <strings.h>
#define _strnicmp strncasecmp
#endif

const char *const dm_mode_names[3] = {"windowed", "borderless", "exclusive"};
const char *const dm_aa_names[AA_COUNT] = {"off", "msaa2", "msaa4", "msaa8", "ssaa2"};

int dm_parse_res(const char *s, int *w, int *h) {
    while (*s && isspace((unsigned char)*s)) s++;
    if (!*s) return 0;
    if (!strcmp(s, "0") || !_strnicmp(s, "desktop", 7) || !_strnicmp(s, "native", 6)) { *w = *h = 0; return 1; }
    char *e;
    long a = strtol(s, &e, 10);
    if (e == s || (*e != 'x' && *e != 'X' && *e != '*')) return 0;
    const char *t = e + 1;
    long b = strtol(t, &e, 10);
    if (e == t || a < 320 || b < 200 || a > 32767 || b > 32767) return 0;
    *w = (int)a;
    *h = (int)b;
    return 1;
}

static int cmp_mode(const void *pa, const void *pb) {
    const dm_mode *a = (const dm_mode *)pa, *b = (const dm_mode *)pb;
    if (a->w != b->w) return b->w - a->w;
    if (a->h != b->h) return b->h - a->h;
    return b->hz - a->hz;
}

int dm_sort_unique(dm_mode *m, int n) {
    if (n <= 0) return 0;
    qsort(m, (size_t)n, sizeof *m, cmp_mode);
    int j = 1;
    for (int i = 1; i < n; i++)
        if (cmp_mode(&m[i], &m[j - 1])) m[j++] = m[i];
    return j;
}

static int listed(const dm_mode *m, int n, int w, int h, int hz) {
    for (int i = 0; i < n; i++)
        if (m[i].w == w && m[i].h == h && (!hz || m[i].hz == hz)) return 1;
    return 0;
}

int dm_pick_refresh(const dm_mode *m, int n, int w, int h, int want, int desk_hz) {
    if (!listed(m, n, w, h, 0)) return 0;
    if (want > 0 && listed(m, n, w, h, want)) return want;
    /* the game runs at 59.94 Hz: a rate that shows every frame the same
     * number of times (Windows lists 59.94 as 59) */
    static const int pref[] = {59, 60, 119, 120, 179, 180, 239, 240};
    for (size_t i = 0; i < sizeof pref / sizeof pref[0]; i++)
        if (listed(m, n, w, h, pref[i])) return pref[i];
    if (desk_hz > 1 && listed(m, n, w, h, desk_hz)) return desk_hz;
    int best = 0;
    for (int i = 0; i < n; i++)
        if (m[i].w == w && m[i].h == h && m[i].hz > best) best = m[i].hz;
    return best;
}

int dm_refresh_even(double hz) {
    if (!(hz > 0.0)) return 0;
    for (int k = 1; k <= 8; k++)
        if (fabs(hz - 60.0 * k) <= 0.5 || fabs(hz - 60000.0 / 1001.0 * k) <= 0.5) return 1;
    return 0;
}

double dm_display_lock(double guest_hz, double display_hz, double tol, int *refreshes) {
    if (refreshes) *refreshes = 0;
    if (!(guest_hz > 0.0) || !(display_hz > 0.0) || !(tol >= 0.0)) return 0.0;
    int k = (int)floor(display_hz / guest_hz + 0.5);
    if (k < 1 || k > 8) return 0.0;
    double r = display_hz / (guest_hz * (double)k);
    if (fabs(r - 1.0) > tol) return 0.0;
    if (refreshes) *refreshes = k;
    return r;
}

int dm_clock_source(double monitor_hz, int on_primary, int exclusive, double dwm_hz, double tol) {
    if (!(monitor_hz > 0.0)) return DM_CLOCK_NONE;
    if (exclusive) return DM_CLOCK_RATE_EXCLUSIVE;
    if (!on_primary) return DM_CLOCK_RATE_SECONDARY;
    if (!(dwm_hz > 0.0)) return DM_CLOCK_RATE_UNMEASURED;
    double r = dwm_hz / monitor_hz;
    if (!(r > 1.0 - tol && r < 1.0 + tol)) return DM_CLOCK_RATE_MISMATCH;
    return DM_CLOCK_PHASE;
}

int dm_meas_step(dm_meas *m, int sampled, int64_t vb, double nominal, int64_t now, double f) {
    if (!sampled || !(nominal > 0.0) || vb <= 0) {
        /* no sample: hold what was measured, for a while */
        if (m->measured > 0.0 && (double)(now - m->last_ok) > DM_MEAS_HOLD_S * f) {
            m->measured = 0.0;
            m->ref_vb = 0;
            return DM_MEAS_EXPIRED;
        }
        return DM_MEAS_NONE;
    }
    m->last_ok = now;
    /* the compositor's period moved further than a rounding wobble: another mode */
    if (m->ref_vb && fabs(nominal / m->ref_nominal - 1.0) > DM_MEAS_SAME) {
        m->ref_vb = vb;
        m->ref_nominal = nominal;
        m->vb = vb;
        int had = m->measured > 0.0;
        m->measured = 0.0;
        return had ? DM_MEAS_MODE : DM_MEAS_FIRST;
    }
    if (m->measured > 0.0 && fabs(nominal / m->measured - 1.0) > DM_MEAS_SAME) {
        m->measured = 0.0;   /* a mode change while not sampled */
        m->ref_vb = 0;
    }
    if (!m->ref_vb) {
        m->ref_vb = vb;
        m->ref_nominal = nominal;
        m->vb = vb;
        return DM_MEAS_FIRST;
    }
    if (vb < m->ref_vb) {   /* the clock went back: a new span, the measured period kept */
        m->ref_vb = vb;
        m->vb = vb;
        return DM_MEAS_BACK;
    }
    m->vb = vb;
    double span = (double)(vb - m->ref_vb);
    if (span < DM_MEAS_SPAN_S * f) return DM_MEAS_NONE;
    /* whole periods: counted with the measured period once there is one (the
     * rounded nominal one drifts by a period every ~20 minutes of span) */
    double per = m->measured > 0.0 ? m->measured : nominal;
    double n = span / per;
    double whole = floor(n + 0.5);
    if (whole >= 1.0 && fabs(n - whole) < 0.25) {
        m->measured = span / whole;
        return DM_MEAS_MEASURED;
    }
    m->ref_vb = vb;   /* missed or odd timestamps: a new span, the measured period kept */
    m->ref_nominal = nominal;
    return DM_MEAS_ODD;
}

const char *dm_clock_source_text(int src) {
    switch (src) {
    case DM_CLOCK_PHASE: return "phase-locked to the primary display";
    case DM_CLOCK_RATE_SECONDARY: return "rate only: the window is on a secondary monitor";
    case DM_CLOCK_RATE_EXCLUSIVE: return "rate only: exclusive fullscreen";
    case DM_CLOCK_RATE_UNMEASURED: return "rate only: no measured vblank times from the compositor (yet)";
    case DM_CLOCK_RATE_MISMATCH: return "rate only: the compositor's clock is not this monitor's";
    case DM_CLOCK_VIRTUAL: return "phase-locked to a virtual display (ILLBLEED_DISPLAY_LOCK_HZ)";
    default: return "no display rate";
    }
}

double dm_phase_error(double t, double vblank, double period) {
    if (!(period > 0.0)) return 0.0;
    double e = fmod(t - vblank, period);
    if (e < 0.0) e += period;
    if (e >= period * 0.5) e -= period;
    return e;
}

double dm_phase_correct(double due, double vblank, double period, double phase, double gain, double step, double *err) {
    double e = dm_phase_error(due - phase, vblank, period);
    if (err) *err = e;
    double c = -gain * e;
    if (c > step) c = step;
    if (c < -step) c = -step;
    return c;
}

double dm_refresh_listed(int hz) {
    if (hz > 0 && hz % 60 == 59) return (hz + 1) * 1000.0 / 1001.0;   /* 59 -> 59.94, 119 -> 119.88 */
    return hz;
}

int dm_pick_mode(const dm_mode *m, int n, int w, int h, int hz, const dm_mode *desk, dm_mode *out) {
    if (w <= 0 || h <= 0) { w = desk->w; h = desk->h; }
    int r = dm_pick_refresh(m, n, w, h, hz, desk->hz);
    if (!r) {   /* not a mode of this monitor (another monitor's setting): the desktop's */
        w = desk->w;
        h = desk->h;
        r = dm_pick_refresh(m, n, w, h, hz, desk->hz);
        if (!r) { if (!desk->w) return 0; r = desk->hz; }
    }
    out->w = w;
    out->h = h;
    out->hz = r;
    return 1;
}

int dm_auto_scale(int out_w, int out_h, float wide, int max_scale) {
    if (max_scale < 1) max_scale = 1;
    if (out_w <= 0 || out_h <= 0) return 1;
    if (!(wide >= 1.f)) wide = 1.f;
    /* the picture is letterboxed into the output at its own aspect */
    double aspect = (4.0 / 3.0) * wide;
    double dw = out_w, dh = out_w / aspect;
    if (dh > out_h) { dh = out_h; dw = out_h * aspect; }
    for (int s = 1; s <= max_scale; s++)
        if (480.0 * s >= dh - 0.5 && 640.0 * wide * s >= dw - 0.5) return s;
    return max_scale;
}

int dm_integer_scale(int out_w, int out_h, float wide, int max_scale) {
    if (max_scale < 1) max_scale = 1;
    if (!(wide >= 1.f)) wide = 1.f;
    int n = 1;
    for (int s = 2; s <= max_scale; s++)
        if (480.0 * s <= out_h + 0.5 && 640.0 * wide * s <= out_w + 0.5) n = s;
    return n;
}

void dm_present_rect(int cw, int ch, float aspect, int integer, int *dx, int *dy, int *dw, int *dh) {
    if (!(aspect > 0.f)) aspect = 4.f / 3.f;
    int w = cw, h = (int)((float)cw / aspect + 0.5f);
    if (h > ch) { h = ch; w = (int)((float)ch * aspect + 0.5f); }
    if (integer) {
        int n = dm_integer_scale(cw, ch, aspect / (4.f / 3.f), 8);
        int ih = 480 * n, iw = (int)((float)ih * aspect + 0.5f);
        if (ih <= ch && iw <= cw) { w = iw; h = ih; }   /* else (below 640x480) as large as fits */
    }
    *dw = w;
    *dh = h;
    *dx = (cw - w) / 2;
    *dy = (ch - h) / 2;
}
float dm_auto_wide(int w, int h) {
    if (w <= 0 || h <= 0) return 0.f;
    /* the menu's ratios, as settings.c computes them (the same float values) */
    static const float std[] = {1.f, (16.f / 10.f) / (4.f / 3.f), (16.f / 9.f) / (4.f / 3.f),
                                (21.f / 9.f) / (4.f / 3.f), (32.f / 9.f) / (4.f / 3.f)};
    double wide = (double)w / (double)h / (4.0 / 3.0);
    if (wide <= 1.0) return 1.f;                               /* 4:3, 5:4 and taller: 4:3 */
    if (wide >= std[4]) return std[4];                         /* wider than 32:9: 32:9 */
    for (size_t i = 0; i < sizeof std / sizeof std[0]; i++)    /* 1366x768 is 16:9 */
        if (fabs(wide / std[i] - 1.0) <= DM_AUTO_SNAP) return std[i];
    return (float)wide;
}

int dm_toggle(int mode, int *last_fs) {
    if (mode == DM_WINDOWED) {
        int f = last_fs && (*last_fs == DM_BORDERLESS || *last_fs == DM_EXCLUSIVE) ? *last_fs : DM_BORDERLESS;
        return f;
    }
    if (last_fs) *last_fs = mode;
    return DM_WINDOWED;
}

int dm_aa_samples(int aa) { return aa == AA_MSAA2 ? 2 : aa == AA_MSAA4 ? 4 : aa == AA_MSAA8 ? 8 : 1; }
int dm_aa_ssaa(int aa) { return aa == AA_SSAA2 ? 2 : 1; }

int dm_clamp_samples(int want, unsigned supported) {
    for (int s = want; s > 1; s >>= 1)
        if (supported & (unsigned)s) return s;
    return 1;
}

int dm_fse_disallow(int mode, const char *env) {
    if (env && !strcmp(env, "driver")) return 0;
    if (env && !strcmp(env, "disallow")) return 1;
    return mode != DM_EXCLUSIVE;
}

/* ------------------------------------------------------------------------
 * State machine
 * ---------------------------------------------------------------------- */
static void logf_(const dm_ops *o, const char *fmt, ...) {
    if (!o->log) return;
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    o->log(o->u, b);
}

/* our mode off the monitor (the window stays where it is) */
static void unset_mode(dm_state *s, const dm_ops *o) {
    if (!s->changed) return;
    if (!o->set_mode(o->u, s->dev, NULL)) logf_(o, "cannot restore the desktop mode of %s", s->dev);
    else logf_(o, "%s back to its desktop mode", s->dev);
    s->changed = 0;
}

/* the window over rect as `kind` (borderless / exclusive), remembered for
 * the "already in effect" test */
static void place_on(dm_state *s, const dm_ops *o, int kind, const int rect[4]) {
    o->place(o->u, kind, rect);
    memcpy(s->rect, rect, sizeof s->rect);
    s->cur = kind;
}

int dm_apply(dm_state *s, const dm_ops *o, int want, int fs_w, int fs_h, int fs_hz) {
    if (want < DM_WINDOWED || want > DM_EXCLUSIVE) want = DM_WINDOWED;
    s->unchanged = 0;
    /* already in effect: nothing at all (no window placement, no mode set) */
    if (want == DM_WINDOWED && s->cur == DM_WINDOWED && !s->changed) {
        s->unchanged = 1;
        return s->cur;
    }
    char dev[64];
    dm_mode cur;
    int rect[4];
    int have_mon = want != DM_WINDOWED && o->monitor(o->u, dev, (int)sizeof dev, &cur, rect);
    if (have_mon && want == DM_BORDERLESS && s->cur == DM_BORDERLESS && !s->changed &&
        !memcmp(rect, s->rect, sizeof rect)) {
        s->unchanged = 1;
        return s->cur;
    }
    int was_exclusive = s->cur == DM_EXCLUSIVE && !s->suspended;
    s->suspended = 0;
    s->pending = 0;
    if (want != DM_EXCLUSIVE && s->changed) {
        unset_mode(s, o);
        /* the monitor's rectangle with its desktop mode back */
        if (want == DM_BORDERLESS) have_mon = o->monitor(o->u, dev, (int)sizeof dev, &cur, rect);
    }
    if (want == DM_WINDOWED) {
        o->place(o->u, DM_WINDOWED, NULL);
        s->cur = DM_WINDOWED;
        return s->cur;
    }
    if (!have_mon) {
        logf_(o, "no monitor for the window: staying windowed");
        o->place(o->u, DM_WINDOWED, NULL);
        s->cur = DM_WINDOWED;
        return s->cur;
    }
    if (want == DM_EXCLUSIVE) {
        /* another monitor than last time: give that one its mode back first */
        if (s->changed && strcmp(s->dev, dev)) unset_mode(s, o);
        dm_mode desk = cur;
        if (o->desktop_mode) o->desktop_mode(o->u, dev, &desk);
        static dm_mode list[1024];
        int n = o->enum_modes(o->u, dev, list, 1024);
        n = dm_sort_unique(list, n);
        dm_mode m;
        if (!dm_pick_mode(list, n, fs_w, fs_h, fs_hz, &desk, &m)) {
            logf_(o, "no display mode list for %s: borderless instead", dev);
            want = DM_BORDERLESS;
        } else {
            if (fs_w > 0 && (m.w != fs_w || m.h != fs_h))
                logf_(o, "%dx%d is not a mode of %s: using %dx%d", fs_w, fs_h, dev, m.w, m.h);
            if (fs_hz > 0 && m.hz != fs_hz) logf_(o, "%d Hz is not listed at %dx%d: using %d Hz", fs_hz, m.w, m.h, m.hz);
            int same = cur.w == m.w && cur.h == m.h && cur.hz == m.hz;
            if (same && was_exclusive && !strcmp(s->dev, dev) && s->mode.w == m.w && s->mode.h == m.h &&
                s->mode.hz == m.hz && !memcmp(rect, s->rect, sizeof rect)) {
                s->unchanged = 1;   /* this mode on this monitor already, window in place */
                return s->cur;
            }
            if (same || o->set_mode(o->u, dev, &m)) {
                if (!same || s->changed) s->changed = 1;   /* the desktop already had it: nothing to undo */
                snprintf(s->dev, sizeof s->dev, "%s", dev);
                s->mode = m;
                logf_(o, "exclusive fullscreen on %s: %dx%d at %d Hz%s", dev, m.w, m.h, m.hz,
                      same ? " (the desktop mode already)" : "");
                /* the monitor's rectangle after the change */
                if (!o->monitor(o->u, dev, (int)sizeof dev, &cur, rect)) {
                    rect[2] = rect[0] + m.w;
                    rect[3] = rect[1] + m.h;
                }
                place_on(s, o, DM_EXCLUSIVE, rect);
                return s->cur;
            }
            logf_(o, "the display driver refused %dx%d at %d Hz on %s: borderless instead", m.w, m.h, m.hz, dev);
            want = DM_BORDERLESS;
        }
        unset_mode(s, o);
        /* the monitor's rectangle with its desktop mode back */
        (void)o->monitor(o->u, dev, (int)sizeof dev, &cur, rect);   /* on failure: the one we have */
    }
    place_on(s, o, DM_BORDERLESS, rect);
    return s->cur;
}

void dm_activate(dm_state *s, const dm_ops *o, int active) {
    if (active) s->pending = 0;   /* a deactivation still waiting: cancelled */
    if (s->cur != DM_EXCLUSIVE) return;
    if (!active && !s->suspended) {
        s->suspended = 1;
        unset_mode(s, o);
        if (o->minimize) o->minimize(o->u);
        logf_(o, "deactivated: desktop mode restored, window minimised");
    } else if (active && s->suspended) {
        s->suspended = 0;
        dm_mode cur;
        int rect[4];
        char dev[64];
        int same = o->monitor(o->u, dev, (int)sizeof dev, &cur, rect) && !strcmp(dev, s->dev) &&
                   cur.w == s->mode.w && cur.h == s->mode.h && cur.hz == s->mode.hz;
        if (!same && !o->set_mode(o->u, s->dev, &s->mode)) {
            logf_(o, "cannot set %dx%d again: borderless", s->mode.w, s->mode.h);
            if (o->monitor(o->u, dev, (int)sizeof dev, &cur, rect)) place_on(s, o, DM_BORDERLESS, rect);
            s->cur = DM_BORDERLESS;
            return;
        }
        if (!same) s->changed = 1;
        if (!o->monitor(o->u, dev, (int)sizeof dev, &cur, rect)) {
            rect[2] = rect[0] + s->mode.w;
            rect[3] = rect[1] + s->mode.h;
        }
        place_on(s, o, DM_EXCLUSIVE, rect);
        logf_(o, "activated: %dx%d at %d Hz again", s->mode.w, s->mode.h, s->mode.hz);
    }
}

int dm_focus_lost(dm_state *s, const dm_ops *o, int other_app, const char *who, double now_ms) {
    if (s->cur != DM_EXCLUSIVE || s->suspended) return 0;
    if (!other_app) {
        logf_(o, "focus moved inside this process (%s): staying exclusive", who ? who : "?");
        return 0;
    }
    if (!s->pending) {
        s->pending = 1;
        s->pending_ms = now_ms;
        logf_(o, "focus to %s: leaving exclusive mode in %d ms unless it comes back", who ? who : "another program",
              DM_DEACTIVATE_DELAY_MS);
    }
    return 1;
}

int dm_tick(dm_state *s, const dm_ops *o, int foreground_ours, double now_ms) {
    if (!s->pending) return 0;
    if (s->cur != DM_EXCLUSIVE || s->suspended) { s->pending = 0; return 0; }
    if (foreground_ours) {
        s->pending = 0;
        logf_(o, "focus back after %.0f ms: stayed exclusive", now_ms - s->pending_ms);
        return 0;
    }
    if (now_ms - s->pending_ms < DM_DEACTIVATE_DELAY_MS) return 0;
    s->pending = 0;
    dm_activate(s, o, 0);
    return 1;
}

void dm_restore(dm_state *s, const dm_ops *o) { unset_mode(s, o); }

/* ------------------------------------------------------------------------
 * --list-display-modes
 * ---------------------------------------------------------------------- */
#ifdef _WIN32
int dm_win_enum(const char *dev, dm_mode *out, int cap) {
    WCHAR wdev[64];
    MultiByteToWideChar(CP_UTF8, 0, dev, -1, wdev, 64);
    int n = 0;
    DEVMODEW d;
    for (DWORD i = 0; n < cap; i++) {
        memset(&d, 0, sizeof d);
        d.dmSize = sizeof d;
        if (!EnumDisplaySettingsExW(wdev, i, &d, 0)) break;
        if (d.dmBitsPerPel && d.dmBitsPerPel != 32) continue;
        if ((d.dmFields & DM_DISPLAYFLAGS) && (d.dmDisplayFlags & DM_INTERLACED)) continue;
        out[n].w = (int)d.dmPelsWidth;
        out[n].h = (int)d.dmPelsHeight;
        out[n].hz = (int)d.dmDisplayFrequency;
        n++;
    }
    return n;
}

int dm_win_current(const char *dev, int registry, dm_mode *out) {   /* dev NULL: the primary display */
    WCHAR wdev[64];
    if (dev) MultiByteToWideChar(CP_UTF8, 0, dev, -1, wdev, 64);
    DEVMODEW d;
    memset(&d, 0, sizeof d);
    d.dmSize = sizeof d;
    if (!EnumDisplaySettingsExW(dev ? wdev : NULL, registry ? ENUM_REGISTRY_SETTINGS : ENUM_CURRENT_SETTINGS, &d, 0)) return 0;
    out->w = (int)d.dmPelsWidth;
    out->h = (int)d.dmPelsHeight;
    out->hz = (int)d.dmDisplayFrequency;
    return out->w > 0;
}

int dm_win_refresh(const char *dev, double *hz) {
    *hz = 0.0;
    if (!dev) return 0;
    WCHAR wdev[64];
    MultiByteToWideChar(CP_UTF8, 0, dev, -1, wdev, 64);
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS || !np) return 0;
    DISPLAYCONFIG_PATH_INFO *paths = (DISPLAYCONFIG_PATH_INFO *)calloc(np, sizeof *paths);
    DISPLAYCONFIG_MODE_INFO *modes = (DISPLAYCONFIG_MODE_INFO *)calloc(nm ? nm : 1, sizeof *modes);
    int ok = 0;
    if (paths && modes && QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths, &nm, modes, NULL) == ERROR_SUCCESS) {
        for (UINT32 i = 0; i < np && !ok; i++) {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME src;
            memset(&src, 0, sizeof src);
            src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            src.header.size = sizeof src;
            src.header.adapterId = paths[i].sourceInfo.adapterId;
            src.header.id = paths[i].sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS || wcscmp(src.viewGdiDeviceName, wdev)) continue;
            DISPLAYCONFIG_RATIONAL r = paths[i].targetInfo.refreshRate;
            if (r.Numerator && r.Denominator) {
                *hz = (double)r.Numerator / (double)r.Denominator;
                ok = 1;
            }
        }
    }
    free(paths);
    free(modes);
    return ok;
}

int display_print_modes(void) {
    DISPLAY_DEVICEW dd;
    int monitors = 0;
    for (DWORD i = 0;; i++) {
        memset(&dd, 0, sizeof dd);
        dd.cb = sizeof dd;
        if (!EnumDisplayDevicesW(NULL, i, &dd, 0)) break;
        if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
        char dev[64], name[128];
        WideCharToMultiByte(CP_UTF8, 0, dd.DeviceName, -1, dev, sizeof dev, NULL, NULL);
        WideCharToMultiByte(CP_UTF8, 0, dd.DeviceString, -1, name, sizeof name, NULL, NULL);
        dm_mode cur = {0, 0, 0}, reg = {0, 0, 0};
        dm_win_current(dev, 0, &cur);
        dm_win_current(dev, 1, &reg);
        static dm_mode list[1024];
        int n = dm_sort_unique(list, dm_win_enum(dev, list, 1024));
        double exact = 0.0;
        if (!dm_win_refresh(dev, &exact)) exact = dm_refresh_listed(cur.hz);
        printf("%s (%s)%s: current %dx%d @ %d Hz (%.3f Hz, %s), desktop (registry) %dx%d @ %d Hz, %d modes\n", dev,
               name, (dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) ? " primary" : "", cur.w, cur.h, cur.hz, exact,
               dm_refresh_even(exact) ? "a multiple of 59.94/60 Hz: sync to display can lock to it" : "uneven: motion judders", reg.w, reg.h, reg.hz, n);
        for (int k = 0; k < n;) {   /* one line per resolution */
            int w = list[k].w, h = list[k].h;
            printf("  %5dx%-5d", w, h);
            for (; k < n && list[k].w == w && list[k].h == h; k++) printf(" %d", list[k].hz);
            int auto_hz = dm_pick_refresh(list, n, w, h, 0, reg.hz);
            printf(" Hz   (auto: %d Hz; auto scale 4:3 %dx, 16:9 %dx)%s\n", auto_hz, dm_auto_scale(w, h, 1.f, 8),
                   dm_auto_scale(w, h, (16.f / 9.f) / (4.f / 3.f), 8),
                   (w > reg.w || h > reg.h) ? "  above the desktop resolution (DSR/VSR or a higher panel mode)" : "");
        }
        monitors++;
    }
    if (!monitors) printf("no monitors attached to the desktop\n");
    return monitors ? 0 : 1;
}
#else
int display_print_modes(void) { return 1; }
int dm_win_enum(const char *dev, dm_mode *out, int cap) { (void)dev; (void)out; (void)cap; return 0; }
int dm_win_current(const char *dev, int registry, dm_mode *out) { (void)dev; (void)registry; (void)out; return 0; }
int dm_win_refresh(const char *dev, double *hz) { (void)dev; *hz = 0.0; return 0; }
#endif

/* ---- after a state load (display.h) ---- */
void dm_hold_start(dm_hold *h, int gpu_recent, int cap) {
    h->left = gpu_recent && cap > 0 ? cap : 0;
    h->held = 0;
}

int dm_hold_slot(dm_hold *h, int gpu, int last, int *ended) {
    *ended = 0;
    if (h->left <= 0) return gpu;
    if (gpu >= 0) { h->left = 0; *ended = 1; return gpu; }
    if (last < 0) { h->left = 0; *ended = 2; return -1; }
    h->held++;
    if (--h->left == 0) *ended = 2;
    return last;
}
