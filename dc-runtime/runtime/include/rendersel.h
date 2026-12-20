/* Renderer and presenter selection at start-up, and the Vulkan crash guard
 * (rendersel.c).  The pure decisions are unit-tested (runtime/tests/
 * test_rendersel.c); pvr_display.c applies them.
 *
 * Renderer (illbleed.ini `renderer`, ILLBLEED_RENDERER): auto (default),
 * vulkan, software ("soft" is read as software).  Auto uses Vulkan unless a
 * Vulkan start crashed earlier (`vulkan_crashed = 1` in the ini); vulkan
 * always tries it (choosing it in Settings clears the record); software
 * never touches Vulkan.  Without a usable Vulkan 1.3 device the software
 * renderer is used whatever the choice.
 *
 * The crash guard: before Vulkan is created (instance, device, then the
 * swapchain at the first picture) a marker file is written next to
 * illbleed.ini (<ini>.vulkan-starting); it is removed once the Vulkan path
 * has run long enough (rsel_marker_done) or the game exits normally.  A
 * marker found at start means the last Vulkan start died (a crash, or the
 * process was ended while hung): this start uses the software renderer,
 * records vulkan_crashed = 1 (a `vulkan` choice becomes auto) and says so;
 * Settings > Display (advanced options) > Renderer tries Vulkan again.  Only
 * with a window and an ini (headless runs and ILLBLEED_INI=none never write
 * or read it; ILLBLEED_VK_GUARD=1 enables it headless, for tests).
 *
 * Presenter (ILLBLEED_PRESENT): auto (default), vulkan, d3d11, gdi.  The
 * Vulkan swapchain shows the Vulkan renderer's high-resolution pictures; the
 * D3D11 and GDI presenters show the native scan-out, so they go with the
 * software renderer: forcing d3d11 or gdi also selects it.  Order: Vulkan
 * (with the Vulkan renderer), then Direct3D 11, then GDI.
 */
#ifndef RENDERSEL_H
#define RENDERSEL_H

#ifdef __cplusplus
extern "C" {
#endif

enum { RENDERER_AUTO = 0, RENDERER_VULKAN = 1, RENDERER_SOFTWARE = 2 };
extern const char *const rsel_renderer_names[3];   /* "auto", "vulkan", "software" */
int rsel_parse_renderer(const char *v, int *out);  /* also "soft", "vk", 0/1/2 */

enum { PRESENT_AUTO = 0, PRESENT_VULKAN = 1, PRESENT_D3D11 = 2, PRESENT_GDI = 3 };
int rsel_parse_present(const char *v);             /* NULL / unknown: auto */

/* why the renderer is what it is */
enum {
    RSEL_VULKAN = 0,           /* trying Vulkan */
    RSEL_SOFT_CHOSEN,          /* renderer = software (Settings, ini or ILLBLEED_RENDERER) */
    RSEL_SOFT_PRESENT,         /* ILLBLEED_PRESENT=d3d11|gdi */
    RSEL_SOFT_CRASH_NOW,       /* the marker was found: the last Vulkan start died */
    RSEL_SOFT_CRASHED_BEFORE,  /* auto with vulkan_crashed = 1 */
    RSEL_SOFT_NO_DEVICE,       /* set later: no usable Vulkan 1.3 device */
    RSEL_SOFT_NO_SWAPCHAIN,    /* set later: Vulkan could not present to the window */
    RSEL_COUNT
};
typedef struct {
    int try_vulkan;
    int why;                   /* RSEL_* */
    int record_crash;          /* write vulkan_crashed = 1 (and renderer auto if it was vulkan) */
    int renderer_after;        /* the option's value to keep (vulkan -> auto after a crash) */
} rsel_decision;
/* option: RENDERER_*; present: PRESENT_*; crashed: the ini's vulkan_crashed;
 * marker: the marker file exists (and the guard is on) */
rsel_decision rsel_decide(int option, int present, int crashed, int marker);
/* the presenters to try, in order, for this renderer; returns how many */
int rsel_presenters(int present, int vulkan_renderer, int out[3]);
const char *rsel_present_name(int p);              /* "the Vulkan swapchain", "Direct3D 11", "GDI" */
/* a one-line reason for logs, Settings and bug reports */
const char *rsel_why_text(int why);
/* the toast at start for a fallback (NULL: none, e.g. the player chose software) */
const char *rsel_toast(int why);
/* the marker can go: the Vulkan path has run long enough.  renders: GPU
 * renders that succeeded; presents: vblanks presented by the Vulkan
 * swapchain; windowed: a window exists (headless guard tests count renders) */
int rsel_marker_done(unsigned long renders, unsigned long presents, int windowed);

/* ---- the marker file (Windows; elsewhere no-ops) ---- */
/* the marker's path for this ini ("" when the ini is off) */
void rsel_marker_path(const char *ini, char *out, unsigned cap);
int rsel_marker_exists(const char *path);
int rsel_marker_write(const char *path);           /* 1 on success */
/* delete it on a short-lived thread (async = 1: the emulation thread never
 * waits for the disk) or now */
void rsel_marker_remove(const char *path, int async);

#ifdef __cplusplus
}
#endif
#endif
