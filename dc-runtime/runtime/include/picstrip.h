/* The picture strip (picstrip.c): a ring of the last ~2 s of PRESENTED
 * pictures, reduced to at most 320x240, for bug reports (bugreport.h).
 *
 * Why: a one-frame flash cannot be found from a save state taken at F12 (the
 * flash is over by then), and a flash made on the host side (the renderer or
 * the presenter) would not show in a replay of the guest at all.  The strip
 * keeps what actually reached the window, so a report shows the flash and,
 * with each frame's guest vblank and render number, whether the game drew it.
 *
 * Writers (one frame each time a picture is shown):
 *   - the Vulkan presenter thread (pvr_vk.c): the swapchain image after the
 *     presenter (letterbox, display gamma, the menus) reduced on the GPU and
 *     read back asynchronously (the presenter waits for its own fence anyway):
 *     picstrip_put_rgba, source 'S';
 *   - the Direct3D 11 / GDI presenters and headless runs (pvr_display.c): the
 *     picture handed to the presenter, sampled on the emulation thread
 *     (76,800 nearest-pixel reads at most): picstrip_put_argb_scaled, 'P' / 'H'.
 * A writer never waits: if the ring is busy (the report is reading it) the
 * frame is skipped.
 *
 * Memory: frames x 320 x 240 x 4 bytes (120 frames: 36.9 MB), allocated at
 * the first frame, freed when the option is turned off.  On with a window by
 * default (illbleed.ini bugreport_strip = 0 / ILLBLEED_BUGREPORT_STRIP=0
 * turn it off); headless runs only with ILLBLEED_BUGREPORT_STRIP=1 (tests).
 * ILLBLEED_BUGREPORT_STRIP_FRAMES=<8..600> sets the length (default 120).
 *
 * The report (bugreport.c): picstrip_freeze at F12 (writers stop), the worker
 * reads the frozen ring (picstrip_snapshot), writes strip.png (a contact
 * sheet, oldest first) and strip.txt (each tile's numbers), then
 * picstrip_thaw.  The formatting functions take a snapshot and call no host
 * API (unit-tested in test_bugreport). */
#ifndef PICSTRIP_H
#define PICSTRIP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PICSTRIP_MAXW 320
#define PICSTRIP_MAXH 240
#define PICSTRIP_FRAMES_DEFAULT 120
#define PICSTRIP_FRAMES_MIN 8
#define PICSTRIP_FRAMES_MAX 600
#define PICSTRIP_COLS 10   /* the report's contact sheet: tiles across */

typedef struct {
    uint64_t vblank;     /* guest vblank (vblank-in count) the picture was handed over at */
    uint64_t render;     /* the guest render the picture is (0: the native scan-out, no render) */
    uint64_t seq;        /* presenter hand-over number (0: not counted) */
    double host_ms;      /* host time it was shown (host_ticks, ms) */
    int slot;            /* the GPU / software picture slot, -1 the native scan-out */
    int w, h;            /* this frame's size (at most PICSTRIP_MAXW x PICSTRIP_MAXH) */
    uint32_t dropped;    /* pictures handed over but not shown since the frame before (presenter drops) */
    uint32_t paused;     /* written by the strip: 0, or the paused pictures this tile stands for */
    char src;            /* 'S' the swapchain image, 'P' the picture handed to the presenter, 'H' headless */
} picstrip_meta;

/* The game is paused (Settings, the quick menu over the paused game) or runs
 * again.  While paused, each picture shown replaces the previous paused one
 * in a single tile, so the ring keeps the pictures from before the pause
 * (0.5.4: a pause filled the whole strip with the one paused frame). */
void picstrip_set_paused(int on);

/* the strip is wanted now: the option (and, headless, ILLBLEED_BUGREPORT_STRIP=1) */
int picstrip_on(void);
/* the frame size for a picture shown at display aspect `aspect` (w / h) */
void picstrip_fit(float aspect, int *w, int *h);

/* a frame of RGBA8 (R in the low byte) rows, w x h, stride `stride` pixels,
 * at most PICSTRIP_MAXW x PICSTRIP_MAXH (the Vulkan presenter's readback) */
void picstrip_put_rgba(const uint32_t *rgba, int w, int h, int stride, const picstrip_meta *m);
/* a frame from a 0xAARRGGBB picture sw x sh shown at display aspect
 * `aspect`, nearest-pixel sampled to picstrip_fit's size */
void picstrip_put_argb_scaled(const uint32_t *argb, int sw, int sh, float aspect, const picstrip_meta *m);

/* ---- the bug report ---- */
typedef struct {
    const uint32_t *px;          /* frame i at px + i * PICSTRIP_MAXW * PICSTRIP_MAXH, 0xAARRGGBB */
    const picstrip_meta *meta;   /* oldest first */
    int n;                       /* frames */
} picstrip_snap;
/* the emulation thread at F12: writers stop (the frame being written, if
 * any, is finished first).  Returns the frames held. */
int picstrip_freeze(void);
/* the frozen ring, oldest first (pointers into it: valid until picstrip_thaw);
 * 0 if there is none */
int picstrip_snapshot(picstrip_snap *out);
void picstrip_thaw(void);
/* bytes held now (the report's text) */
size_t picstrip_bytes(void);

/* the contact sheet: the frames oldest first, `cols` across, each in a
 * PICSTRIP_MAXW x PICSTRIP_MAXH tile (centred) with a 2-pixel gap; malloc'd
 * 0xAARRGGBB, NULL if there are no frames */
uint32_t *picstrip_sheet(const picstrip_snap *s, int cols, int *w, int *h);
/* strip.txt: what the sheet is and each tile's numbers; report_vblank and
 * report_ms are the report's (F12's) guest vblank and host time.  malloc'd. */
char *picstrip_index_text(const picstrip_snap *s, int cols, const char *product, uint64_t report_vblank, double report_ms);

/* tests: the ring's length and a fresh state (frees the ring) */
void picstrip_test_reset(int frames, int on);

#ifdef __cplusplus
}
#endif
#endif
