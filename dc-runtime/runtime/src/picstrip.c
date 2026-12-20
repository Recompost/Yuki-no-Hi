/* The picture strip for bug reports (picstrip.h). */
#include "picstrip.h"
#include "host.h"
#include "hostopt.h"
#include "sh4rt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PS_FRAME ((size_t)PICSTRIP_MAXW * PICSTRIP_MAXH)

static host_lock g_ps_lock = HOST_LOCK_INIT;
static uint32_t *g_px;            /* nframes x PS_FRAME, 0xAARRGGBB */
static picstrip_meta *g_meta;
static int g_nframes;             /* the ring's length (0: not decided yet) */
static uint64_t g_count;          /* frames written since the ring was made */
static int g_frozen;
static int g_forced = -1;         /* tests: picstrip_test_reset's on (-1: the option) */
static volatile int g_paused;     /* picstrip_set_paused: the game is paused (Settings, the quick menu) */
static int g_last_paused;         /* the newest frame was written while paused: the next paused one replaces it */
static uint32_t g_paused_n;       /* the paused pictures the newest tile stands for (its meta.paused) */
/* the report's view, oldest first (made by picstrip_snapshot) */
static picstrip_meta *g_snap_meta;
static uint32_t *g_snap_px;

static int ps_frames_wanted(void) {
    const char *e = getenv("ILLBLEED_BUGREPORT_STRIP_FRAMES");
    int n = e && *e ? atoi(e) : PICSTRIP_FRAMES_DEFAULT;
    if (n < PICSTRIP_FRAMES_MIN) n = PICSTRIP_FRAMES_MIN;
    if (n > PICSTRIP_FRAMES_MAX) n = PICSTRIP_FRAMES_MAX;
    return n;
}

int picstrip_on(void) {
    if (g_forced >= 0) return g_forced;
    if (sh4rt_headless()) {   /* tests only: nothing is presented, the emulation thread would sample */
        static int h = -1;
        if (h < 0) {
            const char *e = getenv("ILLBLEED_BUGREPORT_STRIP");
            h = e && e[0] == '1' && !e[1];
        }
        return h;
    }
    return g_hostopt.bugreport_strip != 0;
}

void picstrip_fit(float aspect, int *w, int *h) {
    if (!(aspect > 0.1f && aspect < 10.f)) aspect = 4.f / 3.f;
    int fw = PICSTRIP_MAXW, fh = (int)((float)PICSTRIP_MAXW / aspect + 0.5f);
    if (fh > PICSTRIP_MAXH) {
        fh = PICSTRIP_MAXH;
        fw = (int)((float)PICSTRIP_MAXH * aspect + 0.5f);
    }
    if (fw < 1) fw = 1;
    if (fh < 1) fh = 1;
    *w = fw;
    *h = fh;
}

/* under the lock: the ring made or dropped as the option says; the frame to
 * write, or NULL (frozen, off, no memory) */
static uint32_t *ps_slot(picstrip_meta **mo) {
    if (g_frozen) return NULL;
    if (!picstrip_on()) {
        if (g_px) {   /* turned off: the memory back */
            free(g_px);
            free(g_meta);
            g_px = NULL;
            g_meta = NULL;
            g_count = 0;
            fprintf(stderr, "[strip] off: the picture strip's memory freed\n");
        }
        return NULL;
    }
    if (!g_px) {
        static int failed;
        if (failed) return NULL;
        if (!g_nframes) g_nframes = ps_frames_wanted();
        g_px = (uint32_t *)malloc((size_t)g_nframes * PS_FRAME * 4);
        g_meta = (picstrip_meta *)calloc((size_t)g_nframes, sizeof *g_meta);
        if (!g_px || !g_meta) {
            free(g_px);
            free(g_meta);
            g_px = NULL;
            g_meta = NULL;
            failed = 1;
            fprintf(stderr, "[strip] no memory for the picture strip (%d frames): bug reports have no strip\n", g_nframes);
            return NULL;
        }
        g_count = 0;
        fprintf(stderr, "[strip] picture strip on: the last %d presented pictures at up to %dx%d (%.1f MB) for bug reports\n",
                g_nframes, PICSTRIP_MAXW, PICSTRIP_MAXH, (double)g_nframes * PS_FRAME * 4 / 1e6);
    }
    /* paused: the paused picture takes one tile, replaced by each later one,
     * so the pictures from before the pause stay in the ring */
    uint64_t at = g_count;
    if (g_paused && g_last_paused && g_count) {
        at = g_count - 1;
        g_count--;   /* the writer's g_count++ puts it back */
        g_paused_n++;
    } else {
        g_paused_n = g_paused ? 1 : 0;
    }
    g_last_paused = g_paused;
    size_t k = (size_t)(at % (uint64_t)g_nframes);
    *mo = &g_meta[k];
    return g_px + k * PS_FRAME;
}

void picstrip_set_paused(int on) { g_paused = on != 0; }

void picstrip_put_rgba(const uint32_t *rgba, int w, int h, int stride, const picstrip_meta *m) {
    if (!rgba || w <= 0 || h <= 0 || w > PICSTRIP_MAXW || h > PICSTRIP_MAXH) return;
    if (!host_lock_try(&g_ps_lock)) return;   /* the report is reading it: this frame is skipped */
    picstrip_meta *mo;
    uint32_t *d = ps_slot(&mo);
    if (d) {
        for (int y = 0; y < h; y++) {
            const uint32_t *s = rgba + (size_t)y * (size_t)stride;
            uint32_t *o = d + (size_t)y * (size_t)w;
            for (int x = 0; x < w; x++) {   /* RGBA8 (R low) -> 0xFFRRGGBB */
                uint32_t c = s[x];
                o[x] = 0xFF000000u | (c & 0xFF00u) | (c & 255) << 16 | ((c >> 16) & 255);
            }
        }
        *mo = *m;
        mo->w = w;
        mo->h = h;
        mo->paused = g_paused_n;
        g_count++;
    }
    host_lock_release(&g_ps_lock);
}

void picstrip_put_argb_scaled(const uint32_t *argb, int sw, int sh, float aspect, const picstrip_meta *m) {
    if (!argb || sw <= 0 || sh <= 0) return;
    if (!host_lock_try(&g_ps_lock)) return;
    picstrip_meta *mo;
    uint32_t *d = ps_slot(&mo);
    if (d) {
        int w, h;
        picstrip_fit(aspect, &w, &h);
        for (int y = 0; y < h; y++) {   /* nearest pixel, at pixel centres */
            const uint32_t *s = argb + (size_t)(((uint64_t)y * 2 + 1) * (uint64_t)sh / ((uint64_t)h * 2)) * (size_t)sw;
            uint32_t *o = d + (size_t)y * (size_t)w;
            for (int x = 0; x < w; x++) o[x] = 0xFF000000u | s[((uint64_t)x * 2 + 1) * (uint64_t)sw / ((uint64_t)w * 2)];
        }
        *mo = *m;
        mo->w = w;
        mo->h = h;
        mo->paused = g_paused_n;
        g_count++;
    }
    host_lock_release(&g_ps_lock);
}

int picstrip_freeze(void) {
    host_lock_acquire(&g_ps_lock);   /* a frame being copied in is finished first (microseconds) */
    g_frozen = 1;
    int n = !g_px ? 0 : g_count < (uint64_t)g_nframes ? (int)g_count : g_nframes;
    host_lock_release(&g_ps_lock);
    return n;
}

int picstrip_snapshot(picstrip_snap *out) {
    memset(out, 0, sizeof *out);
    if (!g_frozen || !g_px) return 0;
    int n = g_count < (uint64_t)g_nframes ? (int)g_count : g_nframes;
    if (!n) return 0;
    free(g_snap_meta);
    free(g_snap_px);
    g_snap_px = NULL;
    /* oldest first: a copy of the metadata, the pixels pointed at in place
     * when the ring has not wrapped, else rotated into a copy */
    g_snap_meta = (picstrip_meta *)malloc((size_t)n * sizeof *g_snap_meta);
    if (!g_snap_meta) return 0;
    size_t first = g_count < (uint64_t)g_nframes ? 0 : (size_t)(g_count % (uint64_t)g_nframes);
    for (int i = 0; i < n; i++) g_snap_meta[i] = g_meta[(first + (size_t)i) % (size_t)g_nframes];
    if (first == 0) {
        out->px = g_px;
    } else {
        g_snap_px = (uint32_t *)malloc((size_t)n * PS_FRAME * 4);
        if (!g_snap_px) return 0;
        size_t tail = (size_t)g_nframes - first;   /* the oldest part, from `first` to the ring's end */
        memcpy(g_snap_px, g_px + first * PS_FRAME, tail * PS_FRAME * 4);
        memcpy(g_snap_px + tail * PS_FRAME, g_px, first * PS_FRAME * 4);
        out->px = g_snap_px;
    }
    out->meta = g_snap_meta;
    out->n = n;
    return n;
}

void picstrip_thaw(void) {
    host_lock_acquire(&g_ps_lock);
    free(g_snap_meta);
    free(g_snap_px);
    g_snap_meta = NULL;
    g_snap_px = NULL;
    g_frozen = 0;
    host_lock_release(&g_ps_lock);
}

size_t picstrip_bytes(void) { return g_px ? (size_t)g_nframes * PS_FRAME * 4 : 0; }

void picstrip_test_reset(int frames, int on) {
    host_lock_acquire(&g_ps_lock);
    free(g_px);
    free(g_meta);
    free(g_snap_meta);
    free(g_snap_px);
    g_px = g_snap_px = NULL;
    g_meta = g_snap_meta = NULL;
    g_count = 0;
    g_frozen = 0;
    g_last_paused = 0;
    g_paused_n = 0;
    g_nframes = frames;
    g_forced = on;
    host_lock_release(&g_ps_lock);
}

/* ---- formatting (no host calls) ---- */
#define PS_GAP 2
#define PS_BG 0xFF202020u

uint32_t *picstrip_sheet(const picstrip_snap *s, int cols, int *w, int *h) {
    if (!s || s->n <= 0 || !s->px || !s->meta) return NULL;
    if (cols < 1) cols = 1;
    if (cols > s->n) cols = s->n;
    int rows = (s->n + cols - 1) / cols;
    int tw = PICSTRIP_MAXW + PS_GAP, th = PICSTRIP_MAXH + PS_GAP;
    int W = cols * tw - PS_GAP, H = rows * th - PS_GAP;
    uint32_t *out = (uint32_t *)malloc((size_t)W * (size_t)H * 4);
    if (!out) return NULL;
    for (size_t i = 0; i < (size_t)W * (size_t)H; i++) out[i] = PS_BG;
    for (int i = 0; i < s->n; i++) {
        const picstrip_meta *m = &s->meta[i];
        int fw = m->w, fh = m->h;
        if (fw <= 0 || fh <= 0 || fw > PICSTRIP_MAXW || fh > PICSTRIP_MAXH) continue;
        int x0 = (i % cols) * tw + (PICSTRIP_MAXW - fw) / 2, y0 = (i / cols) * th + (PICSTRIP_MAXH - fh) / 2;
        const uint32_t *f = s->px + (size_t)i * PS_FRAME;
        for (int y = 0; y < fh; y++) memcpy(out + (size_t)(y0 + y) * (size_t)W + (size_t)x0, f + (size_t)y * (size_t)fw, (size_t)fw * 4);
    }
    *w = W;
    *h = H;
    return out;
}

static const char *ps_src_text(char src) {
    return src == 'S' ? "the window's picture after the presenter (Vulkan swapchain image: letterbox, display gamma and menus included)"
         : src == 'P' ? "the picture handed to the presenter (Direct3D 11 / GDI: before its scaling)"
         : src == 'H' ? "the picture a window would show (headless run)"
                      : "unknown";
}

char *picstrip_index_text(const picstrip_snap *s, int cols, const char *product, uint64_t report_vblank, double report_ms) {
    size_t cap = 4096 + (size_t)(s ? s->n : 0) * 128, n = 0;
    char *t = (char *)malloc(cap);
    if (!t) return NULL;
#define PS_PUT(...) do { int k_ = snprintf(t + n, cap - n, __VA_ARGS__); if (k_ > 0) n += (size_t)k_ < cap - n ? (size_t)k_ : cap - n - 1; } while (0)
    if (cols < 1) cols = 1;
    if (!s || s->n <= 0) {
        PS_PUT("# %s bug report: no picture strip (it was off, or nothing was shown yet)\n", product);
        return t;
    }
    if (cols > s->n) cols = s->n;
    double span = s->meta[s->n - 1].host_ms - s->meta[0].host_ms;
    char src = s->meta[s->n - 1].src;
    PS_PUT("# %s bug report: the last %d pictures shown before the report (%.2f s), in strip.png:\n"
           "# %d across, oldest first (left to right, then down), each reduced to fit %dx%d.\n"
           "# What they are: %s.\n"
           "# The report was made at guest vblank %llu.  Columns:\n"
           "#   tile          its place in strip.png (row, column from 0)\n"
           "#   ms            host time it was shown, in ms before the report\n"
           "#   vblank        the guest vblank the picture was handed to the presenter at\n"
           "#   render        the guest render the picture is (0: the native scan-out, no render)\n"
           "#   shown         the presenter's hand-over number; dropped: hand-overs not shown since the tile before\n"
           "# Reading it: a tile unlike its neighbours with a render number of its own was drawn by the game; one that\n"
           "# shares its render number with normal-looking tiles was changed on the host side (renderer or presenter).\n"
           "# While the game is paused (Settings, the quick menu) one tile holds the newest paused picture, so the\n"
           "# pictures from before the pause stay: \"paused N\" is the paused pictures that tile stands for.\n"
           "#  tile row col        ms     vblank     render      shown dropped slot src  size\n",
           product, s->n, span / 1000.0, cols, PICSTRIP_MAXW, PICSTRIP_MAXH, ps_src_text(src),
           (unsigned long long)report_vblank);
    for (int i = 0; i < s->n; i++) {
        const picstrip_meta *m = &s->meta[i];
        PS_PUT("%6d %3d %3d %9.1f %10llu %10llu %10llu %7u %4d  %c  %dx%d", i, i / cols, i % cols, m->host_ms - report_ms,
               (unsigned long long)m->vblank, (unsigned long long)m->render, (unsigned long long)m->seq, m->dropped, m->slot,
               m->src ? m->src : '?', m->w, m->h);
        if (m->paused) PS_PUT("  paused %u", m->paused);
        PS_PUT("\n");
    }
#undef PS_PUT
    return t;
}
