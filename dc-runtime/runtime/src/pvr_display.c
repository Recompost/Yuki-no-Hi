/* PowerVR2 device glue: STARTRENDER -> render list -> backend -> VRAM;
 * vblank -> scan-out -> host window and frame dumps.  See pvr.h for the
 * environment variables.
 *
 * Backends: the Vulkan backend (pvr_vk.c, default when a Vulkan 1.3 device
 * exists) or the software rasteriser (pvr_soft.c, the reference and the
 * fallback; ILLBLEED_RENDERER=soft), chosen at start-up with the Vulkan
 * crash guard (rendersel.h).  Presenters: the Vulkan swapchain with the
 * Vulkan renderer, else Direct3D 11 (pvr_d3d11.c), else GDI.
 *
 * VRAM policy: every render, whatever the backend, writes the NATIVE-size
 * picture into VRAM at FB_W_SOF1 in the FB_W_CTRL format (the GPU backend
 * reduces its N x picture to native size on the GPU and reads only that
 * back), so render-to-texture (FB_W_SOF1 bit 24), CPU reads of the frame and
 * the scan-out stay exact.  The GPU keeps the high-resolution picture of the
 * last renders in "slots" tagged with their framebuffer address and a hash
 * of the VRAM bytes written; at vblank, when the scanned-out address is a
 * slot's and VRAM there is unchanged (no CPU drawing over it since), the
 * slot is presented instead of the native scan-out.  Otherwise the native
 * scan-out is presented (uploaded to the GPU; Direct3D 11 or GDI without Vulkan).
 * The software renderer uses the same slots in memory (soft_px): a render to
 * a framebuffer keeps its whole picture (pvr_soft_high: the widescreen
 * columns, ILLBLEED_SOFT_SCALE), tagged the same way, and Direct3D 11 / GDI
 * present it at its aspect; at 4:3 and 1x it is the native picture, so no
 * slot is kept and the scan-out is presented as before.
 *
 * The window belongs to the emulation thread: its messages are pumped from
 * the vblank event (60 times a second of guest time), so a guest that stops
 * reaching vblank also stops repainting.  Presentation never waits for the
 * display (spg.c paces the guest).  Closing the window exits the process.
 */
#include "pvr.h"
#include "sh4rt.h"
#include "savestate.h"
#include "hostopt.h"
#include "kbm.h"
#include "display.h"
#include "aica.h"   /* audio_out_hold */
#include "bugreport.h"
#include "rendersel.h"  /* renderer / presenter choice, the Vulkan crash guard */
#include "gamedesc.h"
#include "game.h"       /* sh4rt_game_is_illbleed: render to texture at high resolution */
#include "watchdog.h"
#include "saveicon.h"   /* D2's window icon */
#include "host.h"       /* host_ticks: the fast-forward's picture clock */
#include "qsmeta.h"     /* pvr_thumb_grab: quick saves' pictures */
#include "picstrip.h"   /* bug reports' picture strip */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
static void request_quit(void);
#endif

#define TA_YUV_TEX_BASE 0x005F8148u
#define TA_YUV_TEX_CTRL 0x005F814Cu
#define SOFTRESET       0x005F8008u
#define REGI(a) (((a) - 0x005F8000u) >> 2)

uint8_t *sh4rt_vram(void);

static uint32_t g_regs[0x800];
static int g_stopped;   /* the game stopped responding (stopped_loop): closing the window exits with WD_EXIT_CODE */
static uint64_t g_renders, g_vblanks, g_shown;
static int g_log_left = -1;
static uint32_t *g_scan;           /* last scanned-out frame, 0xAARRGGBB */
static int g_scan_w, g_scan_h, g_scan_ok;
/* g_scan's own size: g_scan_w x g_scan_h is the picture presented, which may
 * be a GPU slot of another size while g_scan keeps the last native scan-out
 * (reading g_scan at the slot's size overran it: code review S-5) */
static int g_scan_nw, g_scan_nh;
static const char *g_dump_dir;
static int g_dump_every = 30, g_dump_high;
static uint64_t g_dump_from, g_dump_to;   /* ILLBLEED_DUMP_FROM / _TO: only vblanks in [from, to] (0: no end) */
static const char *g_rlist_dir;
static int g_rlist_every = 60;
static int g_window_wanted = -1;   /* -1 unknown, 0 headless, 1 window */
static pvr_backend *g_backend;     /* what pvr_render runs */
static pvr_backend *g_vk;          /* the Vulkan backend, NULL if unused */
static int g_vsync;
static double g_ms_sum;            /* render time since the last periodic log */
static uint64_t g_ms_n;

/* high-resolution pictures on the GPU, by framebuffer address */
#define FB_SLOTS 3                 /* slots 0..2 for displayable frames, PVR_VK_SCRATCH for the rest */
static struct {
    uint32_t addr, pitch, bytes, rows, w, h;
    uint64_t hash, used;
    uint64_t seq;                  /* VRAM generation of [lo, hi) when the hash was last right */
    uint32_t lo, hi;               /* the rows' 64-bit-path span */
    int valid;
    uint32_t *soft_px;             /* the software renderer: the picture, 0xAARRGGBB, soft_w x soft_h */
    size_t soft_cap;
    uint32_t soft_w, soft_h;
} g_fb[FB_SLOTS];
static int g_vk_ok;                /* the last GPU render succeeded */

static int vk_wrap_render(pvr_backend *b, const pvr_rlist *rl, uint32_t *rgba) {
    (void)b;
    g_vk_ok = g_vk->render(g_vk, rl, rgba);
    return g_vk_ok;
}
static int vk_wrap_async(pvr_backend *b, const pvr_rlist *rl, uint32_t *rgba) {
    (void)b;
    int r = g_vk->render_async(g_vk, rl, rgba);
    g_vk_ok = r != 0;
    return r;
}
static int vk_wrap_finish(pvr_backend *b) {
    (void)b;
    g_vk_ok = g_vk->finish(g_vk);
    return g_vk_ok;
}
static pvr_backend g_vk_wrap = {"vulkan", NULL, vk_wrap_render, NULL, vk_wrap_async, vk_wrap_finish};

/* ------------------------------------------------------------------------
 * Renderer choice and the Vulkan crash guard (rendersel.h)
 * ---------------------------------------------------------------------- */
void overlay_message(const char *msg);   /* overlay.cpp: a toast */
static int g_rsel_why = RSEL_VULKAN;
static int g_present_req;                /* ILLBLEED_PRESENT: PRESENT_* */
static char g_marker[1100];              /* the crash guard's marker, "" when off */
static int g_marker_live;                /* written by this run and not yet removed */
static unsigned long g_guard_presents;   /* vblanks the Vulkan swapchain presented */
static uint64_t g_guard_r0;              /* g_renders when the guard started */

static void guard_atexit(void) {
    if (g_marker_live) rsel_marker_remove(g_marker, 0);   /* a normal exit is no crash */
    g_marker_live = 0;
}
/* the Vulkan start-up is over (good or not, it did not crash): the marker goes */
static void guard_end(const char *why, int async) {
    if (!g_marker_live) return;
    g_marker_live = 0;
    rsel_marker_remove(g_marker, async);
    fprintf(stderr, "[pvr] Vulkan crash guard: %s, marker removed\n", why);
}
/* once per vblank: the Vulkan path has run long enough */
static void guard_tick(int windowed) {
    if (!g_marker_live) return;
    unsigned long renders = (unsigned long)(g_renders - g_guard_r0);
    if (!rsel_marker_done(renders, g_guard_presents, windowed)) return;
    char why[96];
    snprintf(why, sizeof why, "%lu renders and %lu pictures presented with Vulkan", renders, g_guard_presents);
    guard_end(why, 1);
}

static rsel_decision renderer_decide(void) {
    int option = g_hostopt.renderer;
    const char *e = getenv("ILLBLEED_RENDERER");   /* also for test programs that never read the ini */
    if (e && *e) rsel_parse_renderer(e, &option);
    g_present_req = rsel_parse_present(getenv("ILLBLEED_PRESENT"));
    /* the guard: with a window (the player), or ILLBLEED_VK_GUARD=1 headless; =0 off */
    const char *ge = getenv("ILLBLEED_VK_GUARD");
    int guard = ge && *ge ? atoi(ge) > 0 : g_window_wanted == 1;
    rsel_marker_path(guard ? hostopt_ini_path() : "", g_marker, sizeof g_marker);
    int marker = g_marker[0] && rsel_marker_exists(g_marker);
    rsel_decision d = rsel_decide(option, g_present_req, g_hostopt.vulkan_crashed, marker);
    g_rsel_why = d.why;
    if (d.record_crash) {
        fprintf(stderr, "[pvr] Vulkan crash guard: %s is still there: the last start closed while Vulkan was starting "
                        "(a crash, or ended while hung)\n", g_marker);
        g_hostopt.vulkan_crashed = 1;
        g_hostopt.renderer = d.renderer_after;
        hostopt_save_renderer_state();
    }
    if (marker) rsel_marker_remove(g_marker, 0);   /* recorded, or stale (software chosen) */
    if (d.try_vulkan && g_marker[0]) {
        g_marker_live = rsel_marker_write(g_marker);
        if (g_marker_live) {
            static int once;
            if (!once++) atexit(guard_atexit);
            g_guard_r0 = g_renders;
            fprintf(stderr, "[pvr] Vulkan crash guard: marker %s written\n", g_marker);
        }
    }
    return d;
}
static void renderer_toast(void) {
    const char *t = rsel_toast(g_rsel_why);
    if (!t) return;
    /* rendersel.c (built alone in its test) words it for STILLBLEED: the
     * running product's name instead ("<name> closed while ...") */
    char named[400];
    const char *pn = game_text_get()->product;
    if (pn && *pn && !strncmp(t, "STILLBLEED ", 11)) {
        snprintf(named, sizeof named, "%s %s", pn, t + 11);
        t = named;
    }
    fprintf(stderr, "[pvr] %s\n", t);
    if (g_window_wanted == 1) overlay_message(t);
}

int pvr_renderer_is_vulkan(void) { return g_vk != NULL; }
int pvr_renderer_why(void) { return g_rsel_why; }

void pvr_snapshot_regs(uint32_t *regs) {
    for (uint32_t i = 0; i < 0x800; i++) regs[i] = sh4rt_reg_get(0x005F8000u + 4 * i);
}

static int yuv_write(void *u, sh4_ctx *c, uint32_t a, uint32_t v, int size) {
    (void)u; (void)c; (void)size;
    if (a == TA_YUV_TEX_BASE || a == TA_YUV_TEX_CTRL) {
        sh4rt_reg_set(a, v);
        pvr_yuv_init();
        return 1;
    }
    if (a == SOFTRESET) {        /* bit 0: TA reset */
        sh4rt_reg_set(a, v);
        if (v & 1) pvr_ta_reset();
        return 1;
    }
    return 0;
}

void pvr_init(sh4_ctx *c) {
    (void)c;
    const char *e = getenv("ILLBLEED_PVR_LOG");
    g_log_left = e ? atoi(e) : 3;
    g_dump_dir = getenv("ILLBLEED_DUMP_FRAMES");
    if (g_dump_dir && !g_dump_dir[0]) g_dump_dir = NULL;
    e = getenv("ILLBLEED_DUMP_EVERY");
    if (e && atoi(e) > 0) g_dump_every = atoi(e);
    e = getenv("ILLBLEED_DUMP_HIGH");
    g_dump_high = e && e[0] && e[0] != '0';
    e = getenv("ILLBLEED_DUMP_FROM");
    if (e) g_dump_from = strtoull(e, NULL, 10);
    e = getenv("ILLBLEED_DUMP_TO");
    if (e) g_dump_to = strtoull(e, NULL, 10);
    g_rlist_dir = getenv("ILLBLEED_RLIST_DUMP");
    if (g_rlist_dir && !g_rlist_dir[0]) g_rlist_dir = NULL;
    e = getenv("ILLBLEED_RLIST_EVERY");
    if (e && atoi(e) > 0) g_rlist_every = atoi(e);
    g_window_wanted = !sh4rt_headless();
#ifdef _WIN32
    sh4rt_log_set_quit_hook(request_quit);
#endif
    e = getenv("ILLBLEED_VSYNC");
    g_vsync = e && e[0] && e[0] != '0';
    g_backend = pvr_soft_backend();
    g_vk = NULL;
    rsel_decision d = renderer_decide();
    if (d.try_vulkan) {
        g_vk = pvr_vk_backend();
        if (g_vk) {
            unsigned scale = 2;
            const char *s = getenv("ILLBLEED_SCALE");
            if (s && atoi(s) > 0) scale = (unsigned)atoi(s);
            else if (s && (!strcmp(s, "auto") || !strcmp(s, "0"))) scale = 0;   /* from the output size */
            pvr_vk_set_scale(scale);
            pvr_vk_set_aa(g_hostopt.aa);
            /* the output size before the window exists, and headless:
             * ILLBLEED_OUTPUT_SIZE=WxH, else the primary display's mode */
            int ow = 0, oh = 0;
            const char *os = getenv("ILLBLEED_OUTPUT_SIZE");
            if (!(os && dm_parse_res(os, &ow, &oh) && ow > 0)) {
                dm_mode m;
                ow = oh = 0;
                if (dm_win_current(NULL, 0, &m)) { ow = m.w; oh = m.h; }
            }
            if (ow > 0 && oh > 0) pvr_vk_set_output((uint32_t)ow, (uint32_t)oh);
            g_backend = &g_vk_wrap;
            if (scale)
                fprintf(stderr, "[pvr] renderer: Vulkan (%s), %ux internal resolution\n", pvr_vk_device_name(), pvr_vk_scale());
            else
                fprintf(stderr, "[pvr] renderer: Vulkan (%s), automatic internal resolution (%ux for %dx%d)\n",
                        pvr_vk_device_name(), pvr_vk_scale(), ow, oh);
        } else {
            g_rsel_why = RSEL_SOFT_NO_DEVICE;
            fprintf(stderr, "[pvr] renderer: software (no usable Vulkan device)\n");
            guard_end("Vulkan start-up ended without a device", 0);   /* it did not crash */
        }
    } else fprintf(stderr, "[pvr] renderer: %s\n", rsel_why_text(g_rsel_why));
    {   /* the software renderer's displayed picture (also after a switch from Vulkan) */
        const char *s = getenv("ILLBLEED_SOFT_SCALE");
        if (s && atoi(s) > 0) pvr_soft_set_scale((unsigned)atoi(s));
        if (!g_vk && pvr_soft_scale() > 1) fprintf(stderr, "[pvr] software renderer: %ux internal resolution\n", pvr_soft_scale());
    }
    renderer_toast();
    if (pvr_wide_auto()) display_aspect_auto_now();   /* the window, made later, follows it */
    fprintf(stderr, "[pvr] aspect %.4f (%s%s), translucency sorted per %s\n", 4.f / 3.f * pvr_wide_factor(),
            pvr_wide_factor() > 1.f ? "widescreen" : "4:3", pvr_wide_auto() ? ", auto" : "",
            pvr_oit_enabled() ? "pixel" : "triangle");
    sh4rt_mmio_register(SOFTRESET, 4, NULL, yuv_write, NULL);
    sh4rt_mmio_register(TA_YUV_TEX_BASE, 8, NULL, yuv_write, NULL);
    if (g_dump_dir) fprintf(stderr, "[pvr] dumping every %d-th vblank frame to %s\n", g_dump_every, g_dump_dir);
    if (g_rlist_dir) fprintf(stderr, "[pvr] saving every %d-th render list to %s\n", g_rlist_every, g_rlist_dir);
}

/* ------------------------------------------------------------------------
 * Framebuffer regions (32-bit path addresses) and their content hash
 * ---------------------------------------------------------------------- */
/* Host-side only (compared with itself, never shown to the game): four
 * FNV-1a lanes over the words in turn, so the multiplies do not wait on each
 * other, the 32-bit-path offset stepped by 8 within a bank (pvr_v32) */
static uint64_t hash_fb(const uint8_t *vram, uint32_t addr, uint32_t pitch, uint32_t bytes, uint32_t rows) {
    uint64_t h[4] = {0xCBF29CE484222325ull, 0x84222325CBF29CE4ull, 0x9E3779B97F4A7C15ull, 0xC2B2AE3D27D4EB4Full};
    for (uint32_t y = 0; y < rows; y++) {
        const uint32_t a = addr + y * pitch, n = (bytes + 3) >> 2;
        uint32_t k = 0;
        while (k < n) {
            /* the run of words up to the next 4 MiB bank boundary: offsets 8 apart */
            const uint32_t wa = (a + 4 * k) & ~3u, room = ((((wa & 0x7FFFFFu) | 0x3FFFFFu) + 1u) - (wa & 0x7FFFFFu)) >> 2;
            const uint32_t end = n - k < room ? n : k + room;
            const uint8_t *p = vram + pvr_v32(wa);
            for (; k + 4 <= end; k += 4, p += 32) {
                uint32_t v0, v1, v2, v3;
                memcpy(&v0, p, 4);
                memcpy(&v1, p + 8, 4);
                memcpy(&v2, p + 16, 4);
                memcpy(&v3, p + 24, 4);
                h[0] = (h[0] ^ v0) * 0x100000001B3ull;
                h[1] = (h[1] ^ v1) * 0x100000001B3ull;
                h[2] = (h[2] ^ v2) * 0x100000001B3ull;
                h[3] = (h[3] ^ v3) * 0x100000001B3ull;
            }
            for (; k < end; k++, p += 8) {
                uint32_t v;
                memcpy(&v, p, 4);
                h[k & 3] = (h[k & 3] ^ v) * 0x100000001B3ull;
            }
        }
    }
    uint64_t r = h[0] ^ (h[1] * 0x9E3779B97F4A7C15ull) ^ (h[2] * 0xC2B2AE3D27D4EB4Full) ^ (h[3] * 0x165667B19E3779F9ull);
    return r ^ (r >> 29);
}

/* Deferred renders in flight (see "Deferred renders" below), oldest first:
 * each with the registers it began with, its slot and the VRAM it writes */
#define PEND_MAX PVR_VK_INFLIGHT_MAX
typedef struct {
    pvr_render_stats st;
    int slot, vk_ok;
    uint32_t nstrips;
    uint64_t render_no;        /* g_renders once it began */
    uint32_t lo, hi;           /* 64-bit-path VRAM offsets [lo, hi) it writes (conservative) */
    int bank;                  /* 0/1: only that bank's words in [lo, hi) (a 32-bit-path target), -1: all */
    uint32_t a0, a1;           /* the target in 32-bit-path addresses (0, 0: a texture) */
    uint32_t sof;              /* its FB_W_SOF1 */
    uint32_t regs[0x800];
} pend_t;
static pend_t g_pq[PEND_MAX];
static int g_pq_head, g_pq_n;
static pend_t *pend_at(int i) { return &g_pq[(g_pq_head + i) % PEND_MAX]; }

/* which slot the next render draws into: the one already holding this
 * framebuffer address, else the least recently used; render-to-texture and
 * odd targets use the scratch slot.  A slot a render in flight draws into is
 * that render's: the next render to its address gets it too, a render to
 * another address does not (-1 when every slot is taken: complete one). */
static int pick_slot(uint32_t sof1) {
    if (sof1 & 0x01000000u) return PVR_VK_SCRATCH;
    uint32_t addr = sof1 & 0x7FFFFFu;
    int taken[FB_SLOTS] = {0};
    for (int i = g_pq_n - 1; i >= 0; i--) {
        const pend_t *p = pend_at(i);
        if (p->slot < 0 || p->slot >= FB_SLOTS) continue;
        if (!(p->sof & 0x01000000u) && (p->sof & 0x7FFFFFu) == addr) return p->slot;
        taken[p->slot] = 1;
    }
    for (int i = 0; i < FB_SLOTS; i++)
        if (!taken[i] && g_fb[i].valid && g_fb[i].addr == addr) return i;
    int best = -1;
    for (int i = 0; i < FB_SLOTS; i++) {
        if (taken[i]) continue;
        if (!g_fb[i].valid) return i;
        if (best < 0 || g_fb[i].used < g_fb[best].used) best = i;
    }
    return best;
}

/* the slot's picture is now the one in VRAM at the render's target (regs:
 * the registers the render began with; render_no: its number) */
static void tag_slot(int slot, const pvr_render_stats *st, const uint32_t *regs, uint64_t render_no, int ok) {
    if (slot < 0 || slot >= FB_SLOTS) return;
    g_fb[slot].valid = 0;
    if (!ok) return;
    uint32_t mode = regs[REGI(0x005F8048u)] & 7;
    uint32_t bpp = mode == 4 ? 3 : mode >= 5 ? 4 : 2;
    uint32_t stride = (regs[REGI(0x005F804Cu)] & 0x1FF) * 8;
    uint32_t bytes = st->width * bpp;
    g_fb[slot].addr = regs[REGI(0x005F8060u)] & 0x7FFFFFu;
    g_fb[slot].pitch = stride ? stride : bytes;   /* pvr_write_framebuffer */
    g_fb[slot].bytes = (bytes + 3) & ~3u;
    g_fb[slot].rows = st->height;
    g_fb[slot].w = st->width;
    g_fb[slot].h = st->height;
    g_fb[slot].used = render_no;
    g_fb[slot].hash = hash_fb(sh4rt_vram(), g_fb[slot].addr, g_fb[slot].pitch, g_fb[slot].bytes, g_fb[slot].rows);
    uint32_t a0 = g_fb[slot].addr & ~3u, a1 = g_fb[slot].addr + g_fb[slot].pitch * (g_fb[slot].rows ? g_fb[slot].rows - 1 : 0) + g_fb[slot].bytes;
    if ((a0 & 0x400000u) != ((a1 - 1) & 0x400000u) || a1 > 0x800000u) { g_fb[slot].lo = 0; g_fb[slot].hi = 0x800000u; }
    else { g_fb[slot].lo = pvr_v32(a0) & ~7u; g_fb[slot].hi = (pvr_v32((a1 - 1) & ~3u) & ~7u) + 8; }
    g_fb[slot].seq = sh4rt_vram_range_seq(g_fb[slot].lo, g_fb[slot].hi);
    g_fb[slot].valid = 1;
}

/* nothing wrote the slot's VRAM since its hash was taken or last checked
 * (page generations, memory.c): its picture is still the displayed one */
static int slot_untouched(int i) {
    return g_fb[i].valid && sh4rt_vram_range_seq(g_fb[i].lo, g_fb[i].hi) == g_fb[i].seq;
}

/* the software renderer's render into a framebuffer slot: its kept picture
 * (pvr_soft_high) into the slot, tagged as a GPU one; none (4:3 at 1x, the
 * native picture) leaves the slot invalid */
static void soft_slot_store(int slot, const pvr_render_stats *st, const uint32_t *regs, uint64_t render_no) {
    if (slot < 0 || slot >= FB_SLOTS) return;
    uint32_t w = 0, h = 0;
    const uint32_t *src = pvr_soft_high(&w, &h);
    size_t n = (size_t)w * h;
    if (src && n > g_fb[slot].soft_cap) {
        uint32_t *nb = (uint32_t *)realloc(g_fb[slot].soft_px, n * 4);
        if (nb) { g_fb[slot].soft_px = nb; g_fb[slot].soft_cap = n; }
        else src = NULL;
    }
    if (!src) { g_fb[slot].valid = 0; return; }
    uint32_t *d = g_fb[slot].soft_px;
    for (size_t i = 0; i < n; i++) {   /* RGBA8 (R low) -> 0xAARRGGBB */
        uint32_t c = src[i];
        d[i] = (c & 0xFF00FF00u) | (c & 255) << 16 | ((c >> 16) & 255);
    }
    if (g_hostopt.dither) {   /* the console's 16-bit look (hostopt.h dither) */
        unsigned sc; uint32_t pad;
        pvr_soft_high_geom(&sc, &pad);
        pvr_present_dither(d, w, h, sc, pad, pvr_present_dither_mode(regs[(0x005F8048u - 0x005F8000u) / 4]));
    }
    g_fb[slot].soft_w = w;
    g_fb[slot].soft_h = h;
    tag_slot(slot, st, regs, render_no, 1);
}
/* the software renderer's picture of slot `slot`, or NULL */
static const uint32_t *soft_slot_pic(int slot, int *w, int *h) {
    if (g_vk || slot < 0 || slot >= FB_SLOTS || !g_fb[slot].valid || !g_fb[slot].soft_px || !g_fb[slot].soft_w) return NULL;
    *w = (int)g_fb[slot].soft_w;
    *h = (int)g_fb[slot].soft_h;
    return g_fb[slot].soft_px;
}
/* the display aspect of a slot's picture: the native w x h shown at 4:3
 * (640x480), widened by the picture's extra columns */
static float slot_aspect(int slot, float wide) {
    return (4.f / 3.f) * ((float)g_fb[slot].w / 640.f) / ((float)g_fb[slot].h / 480.f) * wide;
}
/* ... of the software renderer's picture: its width over the native width
 * at its scale (soft_h / h) */
static float soft_slot_aspect(int slot) {
    return slot_aspect(slot, ((float)g_fb[slot].soft_w * (float)g_fb[slot].h) / ((float)g_fb[slot].soft_h * (float)g_fb[slot].w));
}

/* the slot whose picture is what the display scans out now, or -1 */
static int displayed_slot(const uint32_t *regs) {
    if (!g_scan_ok) return -1;
    uint32_t addr = regs[REGI(0x005F8050u)] & 0x7FFFFFu;
    for (int i = 0; i < FB_SLOTS; i++) {
        if (!g_fb[i].valid || g_fb[i].addr != addr) continue;
        if ((uint32_t)g_scan_w != g_fb[i].w || (uint32_t)g_scan_h != g_fb[i].h) return -1;
        if (slot_untouched(i)) return i;
        g_fb[i].seq = sh4rt_vram_range_seq(g_fb[i].lo, g_fb[i].hi);   /* if the hash matches, right as of now */
        if (hash_fb(sh4rt_vram(), g_fb[i].addr, g_fb[i].pitch, g_fb[i].bytes, g_fb[i].rows) != g_fb[i].hash) {
            g_fb[i].valid = 0;   /* VRAM changed behind the renderer */
            return -1;
        }
        return i;
    }
    return -1;
}

/* ------------------------------------------------------------------------
 * Deferred renders.  With the Vulkan backend a render is submitted at
 * STARTRENDER and the emulation goes on while the GPU draws; the picture is
 * read back and written to VRAM (and the slot tagged) when the render is
 * completed, which happens before anything could tell the difference:
 *   - an access to VRAM inside its range by the CPU, DMA or the store queues
 *     (memory.c), the YUV converter, the TA writing VRAM;
 *   - the next render's list build reading its range (render to texture, the
 *     background plane: pvr_render_pending_read);
 *   - hashes and save states, frame dumps and bug reports;
 *   - a vblank that scans out its range other than as the GPU's own picture.
 * Several renders can be in flight (ILLBLEED_GPU_INFLIGHT, default
 * GPU_INFLIGHT_DEFAULT): a render no longer waits for the previous one, only
 * for the one that many renders back.  Each of those observers completes
 * every render in flight, oldest first, so the guest sees the same VRAM bytes
 * at the same points of its execution as with synchronous renders.  Why:
 * after light 2D screens the GPU drops to idle clocks, and the next renders
 * of a 3D scene took ~20 ms each (~1 ms at full clocks) for ~200 ms, plus a
 * 31-38 ms halt of the queue at the clock switch; waiting for each before the
 * next was a run of 21-28 ms intervals and an audio underrun (graphics.md
 * "Renders in flight").  ILLBLEED_GPU_INFLIGHT=1 is the previous behaviour;
 * ILLBLEED_GPU_SYNC=1 waits for every render at once (A/B).
 * ---------------------------------------------------------------------- */
#define GPU_INFLIGHT_DEFAULT PVR_VK_INFLIGHT_MAX
/* D2's renders take ~7 ms of GPU time at 3x with MSAA and per-pixel lists
 * (Illbleed's ~1 ms), so a clock ramp after a light screen (the title, a
 * movie, a card load) slowed them to 60-110 ms each, a backlog 6 renders could
 * not hold: the owner's 0.5.5 log, a 40.8 ms wait for a render of 107 ms GPU
 * time submitted 198.5 ms before, and an audio underrun.  So up to
 * PVR_VK_INFLIGHT_MAX (12) run ahead while the GPU catches up, but once it
 * has been GPU_INFLIGHT_STEADY or more renders behind for GPU_BEHIND_MS (a GPU
 * too slow for the scene, not a ramp) it is kept to GPU_INFLIGHT_STEADY
 * behind as before, so the picture never lags further than that for long. */
#define GPU_INFLIGHT_STEADY 6
#define GPU_BEHIND_MS 1000.0
static double g_behind_since = -1;   /* host ms since the GPU has been GPU_INFLIGHT_STEADY renders behind, -1 not */
int pvr_render_pending;   /* renders in flight (g_pq_n) */
uint32_t pvr_render_pending_lo, pvr_render_pending_hi;   /* every one's range together */
static int g_gpu_sync = -1;
static int g_inflight = 1;   /* renders allowed in flight (ILLBLEED_GPU_INFLIGHT) */
static int g_in_start;       /* inside pvr_start_render's timed part: completions are counted there */

/* the VRAM bytes (64-bit-path offsets [lo, hi)) the render into FB_W_SOF1
 * writes: conservative (the whole span of the rows, both banks if a 32-bit
 * path range crosses into the second one) */
static void target_range(const uint32_t *regs, uint32_t w, uint32_t h, pend_t *p) {
    p->bank = -1;
    p->a0 = p->a1 = 0;
    uint32_t ctrl = regs[REGI(0x005F8048u)], sof = regs[REGI(0x005F8060u)], base = sof & 0x7FFFFFu;
    uint32_t stride = (regs[REGI(0x005F804Cu)] & 0x1FF) * 8, mode = ctrl & 7;
    uint32_t bpp = mode == 4 ? 3 : mode >= 5 ? 4 : 2, pitch = stride ? stride : w * bpp;   /* pvr_write_framebuffer */
    /* the last row writes (x clip's right edge + 1) * bpp bytes, which is more
     * than the pitch when FB_W_LINESTRIDE is narrower than the clipped width
     * (h * pitch missed the end: code review D-4) */
    uint32_t xc = (regs[REGI(0x005F8068u)] >> 16) & 0x7FF;
    if (w && xc > w - 1) xc = w - 1;
    uint32_t row = (xc + 1) * bpp;
    uint32_t len = (h ? (h - 1) * pitch : 0) + (row > pitch ? row : pitch) + 8;
    if (sof & 0x01000000u) {   /* texture: 64-bit path, linear */
        p->lo = base & ~7u;
        p->hi = base + len > 0x800000u ? 0x800000u : base + len;
        return;
    }
    uint32_t a0 = base & ~3u, a1 = base + len;
    if ((a0 & 0x400000u) != ((a1 - 1) & 0x400000u) || a1 > 0x800000u) { p->lo = 0; p->hi = 0x800000u; return; }
    p->lo = pvr_v32(a0) & ~7u;
    p->hi = (pvr_v32((a1 - 1) & ~3u) & ~7u) + 8;
    p->bank = (a0 & 0x400000u) ? 1 : 0;   /* the other bank's words in [lo, hi) are not written */
    p->a0 = a0;
    p->a1 = a1;
}
/* pvr_render_pending and the range of all renders in flight (memory.c's filter) */
static void pend_update(void) {
    uint32_t lo = 0xFFFFFFFFu, hi = 0;
    for (int i = 0; i < g_pq_n; i++) {
        const pend_t *p = pend_at(i);
        if (p->lo < lo) lo = p->lo;
        if (p->hi > hi) hi = p->hi;
    }
    pvr_render_pending_lo = g_pq_n ? lo : 0;
    pvr_render_pending_hi = g_pq_n ? hi : 0;
    pvr_render_pending = g_pq_n;
}

/* ------------------------------------------------------------------------
 * High-resolution render to texture (pvr.h pvr_rtt_ref).  The Vulkan
 * backend writes a render to texture's native 16-bit picture to VRAM like any
 * other (the guest reads exactly that), and also keeps its GPU picture as a
 * capture (pvr_vk_select_rtt).  A later render that samples that texture,
 * while no VRAM page of the target has been written since the render's own
 * write, samples the capture instead: D2's truck cutscene motion blur (a
 * 640x480 RGB565 render to texture at VRAM 0x6D7800 or 0x6E3000, stride
 * 1024, drawn back full screen with a zoomed translucent copy) was the
 * native picture shown at 3x, with stair-steps and the 16-bit dither grid,
 * and in widescreen its 4:3 centre stretched over the wide picture (the
 * quads are 3D, so they span the whole width).  Like the scale or MSAA, this
 * changes the rendered pixels of the renders that sample it (their native
 * reductions in VRAM too, which statehash.c leaves out), never which bytes
 * are written or when.  RGB565 targets sampled as RGB565 only (the
 * capture's alpha is 1, as the texture's).  ILLBLEED_RTT_HIRES=0: the VRAM
 * copy as before; =crop: a 3D draw samples the capture's 4:3 centre (the
 * native picture's columns) rather than its whole width; unset: on for every
 * game but Illbleed (STILLBLEED keeps its released frames), 1: on for all.
 * ---------------------------------------------------------------------- */
typedef struct {
    int used, valid;
    uint32_t base, pitch, mode;    /* target (64-bit-path offset), bytes per row, FB_W_CTRL pack mode */
    uint32_t w, h;                 /* the render's frame */
    uint32_t cx0, cy0, cx1, cy1;   /* pixels written: [cx0, cx1) x [cy0, cy1) */
    uint32_t lo, hi;               /* VRAM written ([lo, hi), target_range) */
    uint64_t seq;                  /* sh4rt_vram_range_seq(lo, hi) right after the write */
    uint64_t render_no;            /* the render whose picture it is (pending until valid) */
    uint32_t serial;               /* pvr_vk_rtt_serial once that render was recorded */
    float wide;                    /* its list's widescreen factor (the capture's aspect) */
} rtt_rec;
static rtt_rec g_rtt[PVR_RTT_MAX];
int pvr_rtt_live;   /* valid records */
static int g_rtt_mode = -1;   /* 0 off, 1 on, 2 crop */
static uint32_t g_rtt_serial0;   /* the capture's serial before the render (rtt_begin) */
static uint64_t g_rtt_renders, g_rtt_lookups, g_rtt_hits, g_rtt_stale, g_rtt_other;
static int rtt_mode(void) {
    if (g_rtt_mode < 0) {
        const char *e = getenv("ILLBLEED_RTT_HIRES");
        if (e && *e) g_rtt_mode = !strcmp(e, "crop") ? 2 : e[0] != '0';
        else g_rtt_mode = !sh4rt_game_is_illbleed();
        if (e && *e) fprintf(stderr, "[pvr] render to texture: %s (ILLBLEED_RTT_HIRES=%s)\n",
                             g_rtt_mode == 0 ? "the native copy in VRAM" : g_rtt_mode == 2 ? "GPU picture, 4:3 centre" : "GPU picture", e);
    }
    return g_rtt_mode;
}
static void rtt_live_update(void) {
    int n = 0;
    for (int i = 0; i < PVR_RTT_MAX; i++) n += g_rtt[i].valid;
    pvr_rtt_live = n;
}
static void rtt_stats(void) {
    if (!g_rtt_renders) return;
    pvr_vk_rtt_stats s;
    pvr_vk_get_rtt_stats(&s);
    fprintf(stderr,
            "[pvr] render to texture at high resolution: %llu renders kept; textures looked up %llu, found %llu (VRAM "
            "written since %llu, not a kept picture %llu); sampled from the GPU picture %llu (%llu draws), left as "
            "decoded: a draw outside what was rendered %llu, second parameter set %llu, no capture %llu\n",
            (unsigned long long)g_rtt_renders, (unsigned long long)g_rtt_lookups, (unsigned long long)g_rtt_hits,
            (unsigned long long)g_rtt_stale, (unsigned long long)g_rtt_other, (unsigned long long)s.textures,
            (unsigned long long)s.draws, (unsigned long long)s.outside, (unsigned long long)s.second,
            (unsigned long long)s.missing);
}
/* pvr_start_render, before the render begins (regs: its registers): which
 * capture it keeps (-1: none).  The record still describes the previous
 * picture there until the render has begun: its list build may sample that
 * one (a feedback effect), and the GPU copies the new picture into the
 * capture after its draws. */
static int rtt_begin(const uint32_t *regs) {
    const uint32_t sof = regs[REGI(0x005F8060u)];
    if (!g_vk || !(sof & 0x01000000u) || !rtt_mode()) return -1;
    const uint32_t base = sof & 0x7FFFFFu;
    int id = -1;
    for (int i = 0; i < PVR_RTT_MAX && id < 0; i++)
        if (g_rtt[i].used && g_rtt[i].base == base) id = i;
    for (int i = 0; i < PVR_RTT_MAX && id < 0; i++)
        if (!g_rtt[i].used) id = i;
    if (id < 0) {   /* the least recently rendered */
        id = 0;
        for (int i = 1; i < PVR_RTT_MAX; i++)
            if (g_rtt[i].render_no < g_rtt[id].render_no) id = i;
    }
    static int atexit_set;
    if (!atexit_set++) atexit(rtt_stats);
    pvr_vk_select_rtt(id);
    g_rtt_serial0 = pvr_vk_rtt_serial(id);
    return id;
}
/* ... after it began (regs: its registers; st: its size; render_no: its
 * number): the record is this render's, valid once it completes */
static void rtt_begun(int id, const uint32_t *regs, const pvr_render_stats *st, uint64_t render_no) {
    pvr_vk_select_rtt(-1);
    if (id < 0) return;
    rtt_rec *r = &g_rtt[id];
    memset(r, 0, sizeof *r);
    r->used = 1;
    r->base = regs[REGI(0x005F8060u)] & 0x7FFFFFu;
    r->mode = regs[REGI(0x005F8048u)] & 7;
    r->pitch = (regs[REGI(0x005F804Cu)] & 0x1FF) * 8;
    const uint32_t xc = regs[REGI(0x005F8068u)], yc = regs[REGI(0x005F806Cu)];
    r->cx0 = xc & 0x7FF;
    r->cx1 = ((xc >> 16) & 0x7FF) + 1;
    r->cy0 = yc & 0x3FF;
    r->cy1 = ((yc >> 16) & 0x3FF) + 1;
    rtt_live_update();
    r->w = st->width;
    r->h = st->height;
    if (!r->pitch) r->pitch = r->w * 2;   /* pvr_write_framebuffer: 0 keeps the list's width */
    if (r->cx1 > r->w) r->cx1 = r->w;
    if (r->cy1 > r->h) r->cy1 = r->h;
    r->render_no = render_no;
    {
        const pvr_rlist *rl = pvr_render_last_rlist();   /* this render's list (pvr_render_begin) */
        r->wide = rl ? rl->frame.wide : pvr_wide_factor();
    }
    r->serial = pvr_vk_rtt_serial(id);
    if (r->serial == g_rtt_serial0) r->serial = 0;   /* the GPU did not keep this picture: never valid */
    g_rtt_renders++;
    static uint32_t logged[8];
    static int nlogged;
    int seen = 0;
    for (int i = 0; i < nlogged; i++) seen |= logged[i] == (r->base | 1u);
    if (!seen && nlogged < 8) {
        logged[nlogged++] = r->base | 1u;
        fprintf(stderr, "[pvr] render %llu to texture at VRAM 0x%06X: frame %ux%u, written [%u,%u)x[%u,%u), %u bytes a row, "
                        "pack mode %u: its GPU picture %s\n",
                (unsigned long long)render_no, r->base, r->w, r->h, r->cx0, r->cx1, r->cy0, r->cy1, r->pitch, r->mode,
                r->mode != 1 ? "not used (RGB565 only)" : r->serial ? "kept" : "not kept");
    }
}
/* render_complete: the render's picture is in VRAM (ok: the GPU drew it) */
static void rtt_complete(const uint32_t *regs, uint64_t render_no, int ok) {
    if (!(regs[REGI(0x005F8060u)] & 0x01000000u)) return;
    for (int i = 0; i < PVR_RTT_MAX; i++) {
        rtt_rec *r = &g_rtt[i];
        if (!r->used || r->render_no != render_no) continue;
        uint32_t len = (r->h ? (r->h - 1) * r->pitch : 0) + r->w * 2 + 8;
        r->lo = r->base & ~7u;
        r->hi = r->base + len > 0x800000u ? 0x800000u : r->base + len;
        r->seq = sh4rt_vram_range_seq(r->lo, r->hi);
        r->valid = ok && r->serial != 0 && r->mode == 1 && r->cx0 < r->cx1 && r->cy0 < r->cy1;
    }
    rtt_live_update();
}
int pvr_rtt_lookup(uint32_t start, uint32_t fmt, int linear, uint32_t stride, uint32_t tw, uint32_t th,
                   pvr_rtt_ref *out) {
    g_rtt_lookups++;
    for (int i = 0; i < PVR_RTT_MAX; i++) {
        rtt_rec *r = &g_rtt[i];
        if (!r->valid || start < r->base || start >= r->base + r->pitch * r->h) continue;
        if (sh4rt_vram_range_seq(r->lo, r->hi) != r->seq) {   /* written since: the VRAM copy is the texture now */
            r->valid = 0;
            rtt_live_update();
            g_rtt_stale++;
            return 0;
        }
        /* RGB565 sampled as RGB565, rows of the target's pitch */
        if (!linear || fmt != 1 || stride * 2 != r->pitch || ((start - r->base) & 1)) { g_rtt_other++; return 0; }
        const uint32_t off = start - r->base;
        g_rtt_hits++;
        memset(out, 0, sizeof *out);
        out->id = i;
        out->serial = r->serial;
        out->x0 = (float)((off % r->pitch) / 2);
        out->y0 = (float)(off / r->pitch);
        out->tw = tw;
        out->th = th;
        out->cx0 = (uint16_t)r->cx0;
        out->cy0 = (uint16_t)r->cy0;
        out->cx1 = (uint16_t)r->cx1;
        out->cy1 = (uint16_t)r->cy1;
        /* written from the frame's corner: its columns are the frame's, so the
         * wide picture's columns line up with them.  The whole frame: any 3D
         * draw maps onto the whole wide picture (0.5.8).  A part of it (D2's
         * final boss afterimage, 512x480 of 640x480): only a draw that covers
         * the frame does (pvr_vk.c rtt_apply; code review D2-3 #2: a monitor
         * in the 3D world would show the wide view squeezed) */
        out->wide3d = 0;
        if (rtt_mode() == 1 && r->cx0 == 0 && r->cy0 == 0)
            out->wide3d = r->cx1 == r->w && r->cy1 == r->h ? PVR_RTT_WIDE_FRAME | PVR_RTT_WIDE_CORNER : PVR_RTT_WIDE_CORNER;
        return 1;
    }
    return 0;
}
/* pvr.h: the texture at start is one of our renders to texture, kept at high
 * resolution with its wide columns (a full-frame 2D copy of it is stretched
 * with the world in widescreen: pvr_rlist.c).  Code review D2-3 #3: only when
 * the draw will sample the capture, so the same tests as pvr_rtt_lookup (an
 * RGB565 texture of the target's rows) and pvr_vk.c rtt_apply (texels at most
 * an eighth past what was written, for a stretched draw), and a capture taken
 * at this frame's aspect (its whole width is mapped onto the frame's); else
 * the copy stays a 2D draw in the 4:3 centre, sampling the VRAM copy */
int pvr_rtt_wide_copy(uint32_t start, uint32_t fmt, int linear, uint32_t stride, uint32_t tw, uint32_t th, float u0,
                      float u1, float v0, float v1, float wide) {
    if (rtt_mode() != 1) return 0;
    for (int i = 0; i < PVR_RTT_MAX; i++) {
        const rtt_rec *r = &g_rtt[i];
        if (!r->valid || start < r->base || start >= r->base + r->pitch * r->h) continue;
        if (r->cx0 != 0 || r->cy0 != 0 || sh4rt_vram_range_seq(r->lo, r->hi) != r->seq) return 0;
        if (!linear || fmt != 1 || stride * 2 != r->pitch || ((start - r->base) & 1)) return 0;
        if (!(fabsf(r->wide - wide) <= 1e-4f * wide)) return 0;
        const uint32_t off = start - r->base;
        const float x0 = (float)((off % r->pitch) / 2), y0 = (float)(off / r->pitch);
        const float mx = (float)(r->cx1 - r->cx0) / 8.f, my = (float)(r->cy1 - r->cy0) / 8.f;
        const float xa = x0 + u0 * (float)tw, xb = x0 + u1 * (float)tw, ya = y0 + v0 * (float)th, yb = y0 + v1 * (float)th;
        return xa >= (float)r->cx0 - 0.5f && xb <= (float)r->cx1 + 0.5f + mx && ya >= (float)r->cy0 - 0.5f &&
               yb <= (float)r->cy1 + 0.5f + my;
    }
    return 0;
}

static void render_complete(int slot, pvr_render_stats *st, uint32_t nstrips, const uint32_t *regs, uint64_t render_no) {
    g_ms_sum += st->ms;
    g_ms_n++;
    overlay_note_render(st->ms);   /* hostopt.h: performance readout */
    if (g_vk) {
        pvr_vk_slot_dither(slot, pvr_present_dither_mode(regs[(0x005F8048u - 0x005F8000u) / 4]));
        tag_slot(slot, st, regs, render_no, g_vk_ok);
        if (pvr_rtt_live || g_rtt_renders) rtt_complete(regs, render_no, g_vk_ok);
    }
    else soft_slot_store(slot, st, regs, render_no);
    if (g_rlist_dir && (render_no - 1) % (uint64_t)g_rlist_every == 0) {   /* renders are not in flight then */
        char path[1024];
        snprintf(path, sizeof path, "%s/render_%06llu.rlist", g_rlist_dir, (unsigned long long)render_no);
        if (!pvr_rlist_save(pvr_render_last_rlist(), path)) fprintf(stderr, "[pvr] cannot write %s\n", path);
    }
    if (g_log_left > 0 || (render_no % 600) == 0) {
        if (g_log_left > 0) g_log_left--;
        uint64_t dec; uint32_t ent; size_t bytes;
        pvr_texcache_stats(&dec, &ent, &bytes);
        fprintf(stderr,
                "[pvr] render %llu (%s%s): %ux%u strips=%u tris=%u culled=%u sortedT=%u modvol=%u -> FB_W_SOF1=0x%08X "
                "mode=%u (%.2f ms, avg %.2f ms) texcache %u entries %zu KiB, %llu decodes\n",
                (unsigned long long)render_no, g_vk ? "vulkan" : "software", g_vk && !g_vk_ok ? " FAILED->soft" : "",
                st->width, st->height, nstrips, st->triangles, st->culled, st->translucent, st->modvol_tris, st->fb_addr,
                st->fb_mode, st->ms, g_ms_sum / (double)g_ms_n, ent, bytes >> 10, (unsigned long long)dec);
        g_ms_sum = 0;
        g_ms_n = 0;
        uint32_t tag = regs[(0x005F808Cu - 0x005F8000u) / 4];
        uint32_t pb = regs[(0x005F8020u - 0x005F8000u) / 4];
        uint32_t bga = ((pb & 0xF00000u) + (tag & 0x1FFFFFu) * 4) & 0x7FFFFFu;
        uint32_t w3[3];
        for (int i = 0; i < 3; i++) memcpy(&w3[i], sh4rt_vram() + pvr_vram32_off(bga + 4u * (uint32_t)i), 4);
        fprintf(stderr,
                "[pvr]   FB_R_CTRL=%08X FB_R_SOF1=%08X FB_R_SIZE=%08X FB_W_CTRL=%08X stride=%u clip=%08X/%08X "
                "SCALER_CTL=%08X BG tag=%08X isp=%08X tsp=%08X tcw=%08X\n",
                regs[0x44 / 4], regs[0x50 / 4], regs[0x5C / 4], regs[0x48 / 4], regs[0x4C / 4],
                regs[0x68 / 4], regs[0x6C / 4], regs[0xF4 / 4], tag, w3[0], w3[1], w3[2]);
    }
}

/* why deferred renders were completed, per render (printed at exit) */
enum { SYNC_NEXT, SYNC_VRAM, SYNC_SCAN, SYNC_DUMP, SYNC_STATE, SYNC_YUV, SYNC_OTHER, SYNC_LIMIT, SYNC_READ, SYNC_SLOT, SYNC_BEHIND, SYNC_N };
static uint64_t g_sync_why[SYNC_N];
static const char *const k_sync_why[SYNC_N] = {"next render", "VRAM access", "vblank scan-out", "dump", "state/hash", "YUV",
                                                "other", "in-flight limit", "list build read", "slot in use",
                                                "GPU behind for long"};
int pvr_sync_reason = SYNC_OTHER;
static uint64_t g_inflight_hist[PEND_MAX + 1];   /* renders in flight after each submission */
static void sync_stats(void) {
    uint64_t n = 0;
    for (int i = 0; i < SYNC_N; i++) n += g_sync_why[i];
    if (!n) return;
    fprintf(stderr, "[pvr] deferred renders completed at:");
    for (int i = 0; i < SYNC_N; i++) if (g_sync_why[i]) fprintf(stderr, " %s %llu", k_sync_why[i], (unsigned long long)g_sync_why[i]);
    fprintf(stderr, " | in flight after a submission:");
    for (int i = 1; i <= PEND_MAX; i++) if (g_inflight_hist[i]) fprintf(stderr, " %d: %llu", i, (unsigned long long)g_inflight_hist[i]);
    fprintf(stderr, "\n");
}

/* completes the oldest render in flight: its picture into VRAM, its slot tagged */
static void sync_oldest(int why) {
    if (!g_pq_n) return;
    pend_t *p = pend_at(0);
    g_sync_why[why < 0 || why >= SYNC_N ? SYNC_OTHER : why]++;
    g_pq_head = (g_pq_head + 1) % PEND_MAX;
    g_pq_n--;
    pend_update();
    int64_t t0 = hostprof_ticks();
    pvr_render_end(p->regs, sh4rt_vram());
    int64_t dt = hostprof_ticks() - t0;
    if (!g_in_start) hostprof_add(HOSTPROF_RENDER, dt);   /* inside pvr_start_render its own timing has it */
#ifdef _WIN32
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    p->st.ms += (double)dt * 1000.0 / (double)f.QuadPart;
#endif
    render_complete(p->slot, &p->st, p->nstrips, p->regs, p->render_no);
}

/* completes every render in flight, oldest first (pvr_sync_reason: why) */
void pvr_render_sync(void) {
    int why = pvr_sync_reason;
    pvr_sync_reason = SYNC_OTHER;
    while (g_pq_n) sync_oldest(why);
}

/* memory.c: an access to [o0, o1] (64-bit-path offsets; phys for its bank)
 * inside the range of all renders in flight */
void pvr_render_pending_access(uint32_t phys, uint32_t o0, uint32_t o1) {
    for (int i = 0; i < g_pq_n; i++) {
        const pend_t *p = pend_at(i);
        if (o1 < p->lo || o0 >= p->hi) continue;
        if (p->bank >= 0) {
            /* the target is one bank's words: an access to the other bank's
             * words in the same span does not touch it */
            int ab = (phys & 0x01000000u) ? (int)((phys >> 22) & 1u)          /* 32-bit path: one bank */
                     : ((o0 >> 3) == (o1 >> 3) && (o0 & 4u) == (o1 & 4u)) ? (int)((o0 >> 2) & 1u) : -1;
            if (ab >= 0 && ab != p->bank) continue;
        }
        pvr_sync_reason = SYNC_VRAM;
        pvr_render_sync();
        return;
    }
}

/* pvr_rlist.c: the list build is about to read [lo, hi) (64-bit-path offsets) */
void pvr_render_pending_read(uint32_t lo, uint32_t hi) {
    for (int i = 0; i < g_pq_n; i++) {
        const pend_t *p = pend_at(i);
        if (hi <= p->lo || lo >= p->hi) continue;
        pvr_sync_reason = SYNC_READ;
        pvr_render_sync();
        return;
    }
}

/* A render that is all screen space (a 2D screen kept 4:3 in widescreen:
 * Illbleed's map and bonus minigame, D2's movies): the game's own test
 * (gamedesc.h screen_space; game_illbleed.c has the why) */
static int screen_space_frame(const sh4_ctx *c) {
    const game_desc_ops *g = game_ops();
    return g->screen_space ? g->screen_space(c) : 0;
}

/* ---- Fast-forward pictures (spg_set_fast_forward: D2's cutscene
 * fast-forward, d2_game.c).  The guest runs unpaced and only a few pictures
 * a second are shown, so most framebuffer renders are skipped: the list the
 * TA built is dropped (no list build, texture decode, GPU work or read-back).
 * Nothing the guest reads comes from a skipped render: render-done is timed
 * by guest cycles at STARTRENDER (spg.c), the picture's VRAM is not read in
 * a scene and statehash.c leaves rendered bytes out of `vram` (the `fb` area
 * catches up with the next renders).  Render-to-texture targets are always
 * rendered (later frames sample them).  One framebuffer render is kept every
 * FF_KEEP_MS of host time; pvr_vblank presents a picture only when the
 * display scans out a kept render it has not shown yet (a stale buffer
 * would flicker), or after FF_SHOW_MAX_MS without one. */
#define FF_KEEP_MS     40.0
#define FF_SHOW_MAX_MS 250.0
/* The GPU's pace (0.5.7).  A kept render went on the queue every FF_KEEP_MS
 * whatever the GPU's speed, and the up to 12 renders in flight were what the
 * emulation then waited on: the owner's 0.5.6 play, a heavy scene at 15 ms of
 * GPU time a render, fast-forwarded at 1.4x with intervals of 20-34 ms of
 * render; and once it ended, the first frames of play waited 22-39 ms on the
 * backlog (vblanks 286945, 311627).  While fast-forwarding, a framebuffer
 * render is kept only when the GPU has fewer than FF_GPU_AHEAD renders
 * unfinished (FF_SHOW_MAX_MS still forces one, so the picture moves), and the
 * renders in flight are held to FF_INFLIGHT (renders to texture, always
 * drawn, wait there rather than pile up): the guest runs on, and play starts
 * with at most that backlog.  Nothing the guest reads changes (a skipped
 * render was never read: above).  ILLBLEED_FF_GPU_PACE=0: the 0.5.6 way. */
#define FF_GPU_AHEAD 2
#define FF_INFLIGHT  3
static int g_ff_pace = -1;
static int ff_gpu_pace(void) {
    if (g_ff_pace < 0) {
        const char *e = getenv("ILLBLEED_FF_GPU_PACE");
        g_ff_pace = !(e && e[0] == '0');
    }
    return g_ff_pace;
}
static double g_ff_kept_ms = -1e9, g_ff_shown_ms = -1e9;   /* host ms of the last kept render / present */
static uint64_t g_ff_shown_no;     /* render_no of the last picture presented while fast-forwarding */
static uint64_t g_ff_kept, g_ff_skipped, g_ff_gpu_skipped;
static int g_ff_was;
static double ff_now_ms(void) { return host_ticks_to_ms(host_ticks()); }
static void ff_note(void) {   /* fast-forward started / ended: counts and the log */
    int on = spg_fast_forward();
    if (on == g_ff_was) return;
    g_ff_was = on;
    if (on) {
        g_ff_kept = g_ff_skipped = g_ff_gpu_skipped = 0;
        g_ff_kept_ms = g_ff_shown_ms = -1e9;
        g_ff_shown_no = 0;
    } else {
        fprintf(stderr, "[pvr] fast-forward: %llu renders drawn, %llu skipped (%llu of them with the GPU behind)\n",
                (unsigned long long)g_ff_kept, (unsigned long long)g_ff_skipped, (unsigned long long)g_ff_gpu_skipped);
    }
}
/* this render (registers in regs) is skipped */
static int ff_skip_render(const uint32_t *regs) {
    ff_note();
    if (!g_ff_was || g_rlist_dir || (regs[REGI(0x005F8060u)] & 0x01000000u)) return 0;
    double now = ff_now_ms();
    if (now - g_ff_kept_ms >= FF_KEEP_MS && g_vk && ff_gpu_pace() && now - g_ff_kept_ms < FF_SHOW_MAX_MS &&
        pvr_vk_unfinished() >= FF_GPU_AHEAD) {   /* the GPU is behind: not one more picture for it yet */
        g_ff_skipped++;
        g_ff_gpu_skipped++;
        return 1;
    }
    if (now - g_ff_kept_ms >= FF_KEEP_MS) {
        g_ff_kept_ms = now;
        g_ff_kept++;
        return 0;
    }
    g_ff_skipped++;
    return 1;
}
/* pvr_vblank while fast-forwarding: present the picture of render `no` now */
static int ff_present_now(uint64_t no) {
    ff_note();
    double now = ff_now_ms();
    if (no > g_ff_shown_no || now - g_ff_shown_ms >= FF_SHOW_MAX_MS) {
        if (no > g_ff_shown_no) g_ff_shown_no = no;
        g_ff_shown_ms = now;
        return 1;
    }
    return 0;
}

void pvr_start_render(sh4_ctx *c) {
    if (g_window_wanted < 0) pvr_init(c);
    if (g_gpu_sync < 0) {
        atexit(sync_stats);
        const char *e = getenv("ILLBLEED_GPU_SYNC");
        g_gpu_sync = e && e[0] == '1';
        e = getenv("ILLBLEED_GPU_INFLIGHT");
        g_inflight = e && *e ? atoi(e) : GPU_INFLIGHT_DEFAULT;
        if (g_inflight < 1) g_inflight = 1;
        if (g_inflight > PEND_MAX) g_inflight = PEND_MAX;
        if (g_rlist_dir) g_inflight = 1;   /* render list dumps save the list of the render completed */
        if (g_vk) {
            if (g_gpu_sync) fprintf(stderr, "[pvr] GPU renders synchronous (ILLBLEED_GPU_SYNC=1)\n");
            else fprintf(stderr, "[pvr] GPU renders deferred until the guest can see them, up to %d in flight\n", g_inflight);
        }
    }
    const int defer = g_vk && !g_gpu_sync;
    /* the renders in flight: all of them first without deferring (or with
     * one in flight at most, the old way); else only as many as keep this one
     * within the limit.  A render whose target this one reads is completed
     * during the list build (pvr_render_pending_read). */
    pvr_sync_reason = SYNC_NEXT;
    if (!defer || g_inflight <= 1) pvr_render_sync();
    while (g_pq_n >= g_inflight) sync_oldest(SYNC_LIMIT);
    if (defer && spg_fast_forward() && ff_gpu_pace() && !g_rlist_dir) {   /* fast-forward: a short backlog (FF_INFLIGHT) */
        int done = g_pq_n - pvr_vk_unfinished();   /* drawn already: completing them waits for nothing */
        while (done-- > 0 && g_pq_n) sync_oldest(SYNC_LIMIT);
        /* still FF_INFLIGHT or more (the backlog from before the fast-forward,
         * renders to texture): one more per submission, spread, not one long wait */
        if (g_pq_n >= FF_INFLIGHT) sync_oldest(SYNC_LIMIT);
    }
    if (defer && g_inflight > GPU_INFLIGHT_STEADY) {   /* behind for long: no further than the steady depth */
        double now = ff_now_ms();
        if (pvr_vk_unfinished() < GPU_INFLIGHT_STEADY) g_behind_since = -1;
        else if (g_behind_since < 0) g_behind_since = now;
        else if (now - g_behind_since >= GPU_BEHIND_MS) {
            /* back to the steady depth one render per submission (each
             * submission completes the finished ones and two unfinished
             * while above it, one at it): spread, not one long wait */
            int u = pvr_vk_unfinished(), take = (g_pq_n - u) + (u > GPU_INFLIGHT_STEADY ? 2 : 1);
            while (take-- > 0 && g_pq_n) sync_oldest(SYNC_BEHIND);
        }
    }
    pvr_sync_reason = SYNC_OTHER;
    pvr_render_stats st;
    memset(&st, 0, sizeof st);
    pvr_snapshot_regs(g_regs);
    if (ff_skip_render(g_regs)) {   /* fast-forward: a picture nobody will see */
        g_renders++;
        pvr_ta_reset();
        return;
    }
    pvr_set_screen_frame(screen_space_frame(c));
    {   /* the game's render zoom (D2's cutscene zoom, d2_wide.c): framebuffer renders only, not render to texture */
        const game_desc_ops *g = game_ops();
        float z = g->render_zoom ? g->render_zoom() : 1.f;
        pvr_set_zoom((g_regs[REGI(0x005F8060u)] & 0x01000000u) ? 1.f : z);
        /* black beside the 4:3 centre (D2's rifle scope; framebuffer renders only) */
        pvr_set_pillar(!(g_regs[REGI(0x005F8060u)] & 0x01000000u) && g->pillar && g->pillar());
    }
    const pvr_list *l = pvr_ta_list();
    int slot = -1;
    if (g_vk) {
        while ((slot = pick_slot(g_regs[REGI(0x005F8060u)])) < 0) sync_oldest(SYNC_SLOT);
        /* a slot taken over from another address no longer holds that
         * address's picture once this render is on the queue: a vblank
         * scanning that address out must not present it (it uses VRAM) */
        if (slot >= 0 && slot < FB_SLOTS && g_fb[slot].valid && g_fb[slot].addr != (g_regs[REGI(0x005F8060u)] & 0x7FFFFFu))
            g_fb[slot].valid = 0;
        pvr_vk_select_slot(slot);
        g_vk_ok = 0;
    } else {   /* the software renderer keeps the picture of a framebuffer render (soft_slot_store) */
        slot = pick_slot(g_regs[REGI(0x005F8060u)]);
        if (slot >= 0 && slot < FB_SLOTS && g_fb[slot].valid && g_fb[slot].addr != (g_regs[REGI(0x005F8060u)] & 0x7FFFFFu))
            g_fb[slot].valid = 0;
        pvr_soft_set_keep(slot >= 0 && slot < FB_SLOTS);
    }
#ifdef _WIN32
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
#endif
    const int rtt = rtt_begin(g_regs);   /* render to texture: the GPU keeps its picture too */
    g_in_start = 1;
    int deferred = pvr_render_begin(l, g_regs, sh4rt_vram(), g_backend, &st, defer);
    g_in_start = 0;
#ifdef _WIN32
    QueryPerformanceCounter(&t1);
    st.ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
    hostprof_add(HOSTPROF_RENDER, t1.QuadPart - t0.QuadPart);
#endif
    g_renders++;
    rtt_begun(rtt, g_regs, &st, g_renders);
    if (deferred) {
        pend_t *p = pend_at(g_pq_n);
        p->st = st;
        p->slot = slot;
        p->vk_ok = g_vk_ok;
        p->nstrips = l->nstrips;
        p->render_no = g_renders;
        p->sof = g_regs[REGI(0x005F8060u)];
        memcpy(p->regs, g_regs, sizeof p->regs);
        if (slot >= 0 && slot < FB_SLOTS) { g_fb[slot].w = st.width; g_fb[slot].h = st.height; }
        target_range(g_regs, st.width, st.height, p);
        g_pq_n++;
        pend_update();
        g_inflight_hist[g_pq_n]++;
        pvr_ta_reset();
        return;
    }
    render_complete(slot, &st, l->nstrips, g_regs, g_renders);
    pvr_ta_reset();
}

/* ------------------------------------------------------------------------
 * BMP dump (32-bit, bottom-up)
 * ---------------------------------------------------------------------- */
static void disp_put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

int pvr_write_bmp(const char *path, const uint32_t *argb, int w, int h) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    uint8_t hdr[54];
    memset(hdr, 0, sizeof hdr);
    uint32_t img = (uint32_t)w * (uint32_t)h * 3u;
    uint32_t row = ((uint32_t)w * 3u + 3u) & ~3u;
    img = row * (uint32_t)h;
    hdr[0] = 'B'; hdr[1] = 'M';
    disp_put32(hdr + 2, 54 + img);
    disp_put32(hdr + 10, 54);
    disp_put32(hdr + 14, 40);
    disp_put32(hdr + 18, (uint32_t)w);
    disp_put32(hdr + 22, (uint32_t)h);
    hdr[26] = 1; hdr[28] = 24;
    disp_put32(hdr + 34, img);
    fwrite(hdr, 1, sizeof hdr, f);
    uint8_t *line = (uint8_t *)calloc(1, row);
    for (int y = h - 1; y >= 0 && line; y--) {
        for (int x = 0; x < w; x++) {
            uint32_t c = argb[(size_t)y * w + x];
            line[x * 3] = (uint8_t)c; line[x * 3 + 1] = (uint8_t)(c >> 8); line[x * 3 + 2] = (uint8_t)(c >> 16);
        }
        fwrite(line, 1, row, f);
    }
    free(line);
    fclose(f);
    return 0;
}

static void dump_high(int slot) {
    static uint32_t *px;
    uint32_t w = 0, h = 0;
    char path[1024];
    int sw, sh;
    const uint32_t *sp = soft_slot_pic(slot, &sw, &sh);
    if (sp) {   /* the software renderer's picture (no presenter filter to show: no _out.bmp) */
        snprintf(path, sizeof path, "%s/frame_%06llu_high.bmp", g_dump_dir, (unsigned long long)g_vblanks);
        pvr_write_bmp(path, sp, sw, sh);
        return;
    }
    if (!g_vk || !pvr_vk_read_slot(slot, &px, &w, &h)) return;
    for (size_t i = 0; i < (size_t)w * h; i++) {   /* RGBA8 (R low) -> 0xAARRGGBB */
        uint32_t c = px[i];
        px[i] = (c & 0xFF00FF00u) | (c & 255) << 16 | ((c >> 16) & 255);
    }
    snprintf(path, sizeof path, "%s/frame_%06llu_high.bmp", g_dump_dir, (unsigned long long)g_vblanks);
    pvr_write_bmp(path, px, (int)w, (int)h);
    /* with ILLBLEED_OUTPUT_SIZE: also the picture as presented at that size
     * (letterboxed rectangle, area filter, then the display gamma when it is
     * not 1.00), when it is a reduction */
    const char *os = getenv("ILLBLEED_OUTPUT_SIZE");
    int ow, oh;
    if (os && dm_parse_res(os, &ow, &oh) && ow > 0 && oh > 0) {
        float aspect = (float)w / (float)h;   /* the slot's picture is at the display aspect */
        uint32_t dw = (uint32_t)ow, dh = (uint32_t)((float)ow / aspect + 0.5f);
        if (dh > (uint32_t)oh) { dh = (uint32_t)oh; dw = (uint32_t)((float)oh * aspect + 0.5f); }
        if (dw <= w && dh <= h && pvr_vk_read_slot_presented(slot, &px, dw, dh, -1)) {
            for (size_t i = 0; i < (size_t)dw * dh; i++) {
                uint32_t c = px[i];
                px[i] = (c & 0xFF00FF00u) | (c & 255) << 16 | ((c >> 16) & 255);
            }
            snprintf(path, sizeof path, "%s/frame_%06llu_out.bmp", g_dump_dir, (unsigned long long)g_vblanks);
            pvr_write_bmp(path, px, (int)dw, (int)dh);
        }
    }
}

/* ------------------------------------------------------------------------
 * The picture strip (picstrip.h): the vblank and render of the picture the
 * window shows (set by pvr_vblank before it presents)
 * ---------------------------------------------------------------------- */
static uint64_t g_strip_vb, g_strip_render;
static void strip_meta(picstrip_meta *m, int slot, char src) {
    memset(m, 0, sizeof *m);
    m->vblank = g_strip_vb;
    m->render = slot >= 0 ? g_strip_render : 0;
    m->slot = slot;
    m->src = src;
    m->host_ms = host_ticks_to_ms(host_ticks());
}
/* headless (tests, ILLBLEED_BUGREPORT_STRIP=1): the picture a window would
 * show, sampled on the emulation thread (a GPU slot is read back: tests only) */
static void strip_headless(int shown) {
    picstrip_meta m;
    int sw, sh;
    const uint32_t *sp = g_scan_ok ? soft_slot_pic(shown, &sw, &sh) : NULL;
    if (sp) {
        strip_meta(&m, shown, 'H');
        picstrip_put_argb_scaled(sp, sw, sh, soft_slot_aspect(shown), &m);
        return;
    }
    uint32_t w, h;
    if (g_vk && g_scan_ok && shown >= 0 && pvr_vk_slot_size(shown, &w, &h) == 1) {
        int fw, fh;
        picstrip_fit(slot_aspect(shown, pvr_vk_slot_wide(shown)), &fw, &fh);
        uint32_t *px = NULL;
        pvr_sync_reason = SYNC_DUMP;
        pvr_render_sync();
        if ((uint32_t)fw <= w && (uint32_t)fh <= h && pvr_vk_read_slot_scaled(shown, &px, (uint32_t)fw, (uint32_t)fh) == 1) {
            strip_meta(&m, shown, 'H');
            picstrip_put_rgba(px, fw, fh, fw, &m);
        }
        free(px);
        return;
    }
    if (g_scan_ok && g_scan) {
        strip_meta(&m, -1, 'H');
        picstrip_put_argb_scaled(g_scan, g_scan_w, g_scan_h, 4.f / 3.f, &m);
    }
}

/* ------------------------------------------------------------------------
 * Window
 * ---------------------------------------------------------------------- */
#ifdef _WIN32
static HWND g_hwnd;
static int g_window_failed;
static int g_vk_present = -1;      /* -1 untried, 0 GDI, 1 Vulkan swapchain, 2 Direct3D 11 */

/* Vulkan has a device but cannot present to the window (its swapchain or
 * surface failed at the first picture): the software renderer from now on,
 * since the other presenters cannot show the GPU's pictures (rendersel.h) */
static void renderer_to_soft(int why) {
    if (!g_vk) return;
    pvr_render_sync();   /* a render in flight completes first */
    g_backend = pvr_soft_backend();
    g_vk = NULL;
    for (int i = 0; i < FB_SLOTS; i++) g_fb[i].valid = 0;
    g_rsel_why = why;
    fprintf(stderr, "[pvr] renderer: %s, from now on\n", rsel_why_text(why));
    guard_end("Vulkan cannot present: the software renderer took over", 1);
    renderer_toast();
}

int pvr_presenter(void) {
    return g_vk_present == 1 ? PRESENT_VULKAN : g_vk_present == 2 ? PRESENT_D3D11 : g_vk_present == 0 ? PRESENT_GDI : 0;
}
const char *pvr_presenter_text(void) {
    static char s[288];
    if (!g_hwnd) snprintf(s, sizeof s, "none (no window)");
    else if (g_vk_present == 1) snprintf(s, sizeof s, "the Vulkan swapchain (%s)", pvr_vk_device_name());
    else if (g_vk_present == 2) snprintf(s, sizeof s, "Direct3D 11 (%s)", pvr_d3d11_device());
    else if (g_vk_present == 0) snprintf(s, sizeof s, "GDI");
    else snprintf(s, sizeof s, "not chosen yet");
    return s;
}
static LARGE_INTEGER g_title_t0;
static uint64_t g_title_v0, g_title_r0;

/* ---- display modes (display.h): windowed / borderless / exclusive ----
 * The process is per-monitor DPI aware, so the client area is in physical
 * pixels: the swapchain matches the display (no DWM scaling) and the
 * automatic internal resolution sees the real output size.  The windowed
 * size is scaled by the monitor's DPI so it looks as before. */
static dm_state g_dm;
static WINDOWPLACEMENT g_wp_saved;     /* the windowed placement while fullscreen */
static int g_wp_have;
static volatile LONG g_dm_request;     /* apply g_hostopt.display_mode at the next vblank */
static LPTOP_LEVEL_EXCEPTION_FILTER g_prev_filter;

static int w_monitor(void *u, char *dev, int devcap, dm_mode *cur, int rect[4]) {
    (void)u;
    HMONITOR mon = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXA mi;
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    if (!mon || !GetMonitorInfoA(mon, (MONITORINFO *)&mi)) return 0;
    snprintf(dev, (size_t)devcap, "%s", mi.szDevice);
    rect[0] = mi.rcMonitor.left;
    rect[1] = mi.rcMonitor.top;
    rect[2] = mi.rcMonitor.right;
    rect[3] = mi.rcMonitor.bottom;
    if (!dm_win_current(dev, 0, cur)) { cur->w = rect[2] - rect[0]; cur->h = rect[3] - rect[1]; cur->hz = 60; }
    return 1;
}
static int w_desktop(void *u, const char *dev, dm_mode *out) { (void)u; return dm_win_current(dev, 1, out); }
static int w_enum(void *u, const char *dev, dm_mode *out, int cap) { (void)u; return dm_win_enum(dev, out, cap); }
/* a display mode change blocks this (the emulation) thread for 600-800 ms:
 * the host audio is told, so the queue running dry fades and re-buffers
 * without counting an underrun; released a few vblanks after the change */
static int g_audio_hold_left;
static int g_paused;   /* settings_pause: the hold stays on (a mode change meanwhile must not end it) */
static void audio_hold_for_mode_change(void) {
    audio_out_hold(1);
    g_audio_hold_left = 3;
}
static void audio_hold_vblank(void) {
    if (g_audio_hold_left && --g_audio_hold_left == 0 && !g_paused) audio_out_hold(0);
}
static int w_set_mode(void *u, const char *dev, const dm_mode *m) {
    (void)u;
    if (m && (!g_hwnd || g_window_wanted != 1)) return 0;   /* headless (ILLBLEED_WINDOW=0): never a mode change */
    audio_hold_for_mode_change();
    if (!m) return ChangeDisplaySettingsExA(dev, NULL, NULL, 0, NULL) == DISP_CHANGE_SUCCESSFUL;
    DEVMODEA dm;
    memset(&dm, 0, sizeof dm);
    dm.dmSize = sizeof dm;
    dm.dmPelsWidth = (DWORD)m->w;
    dm.dmPelsHeight = (DWORD)m->h;
    dm.dmDisplayFrequency = (DWORD)m->hz;
    dm.dmBitsPerPel = 32;
    dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_BITSPERPEL;
    LONG r = ChangeDisplaySettingsExA(dev, &dm, NULL, CDS_FULLSCREEN, NULL);
    if (r != DISP_CHANGE_SUCCESSFUL) fprintf(stderr, "[display] ChangeDisplaySettingsEx %dx%d@%d: %ld\n", m->w, m->h, m->hz, (long)r);
    return r == DISP_CHANGE_SUCCESSFUL;
}
static void w_place(void *u, int kind, const int rect[4]) {
    (void)u;
    LONG_PTR st = GetWindowLongPtrA(g_hwnd, GWL_STYLE);
    if (kind == DM_WINDOWED) {
        SetWindowLongPtrA(g_hwnd, GWL_STYLE, (st & ~(LONG_PTR)WS_POPUP) | WS_OVERLAPPEDWINDOW);
        if (g_wp_have) SetWindowPlacement(g_hwnd, &g_wp_saved);
        SetWindowPos(g_hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
        g_wp_have = 0;
        return;
    }
    if (!g_wp_have && (st & WS_OVERLAPPEDWINDOW)) {
        g_wp_saved.length = sizeof g_wp_saved;
        g_wp_have = GetWindowPlacement(g_hwnd, &g_wp_saved) != 0;
    }
    SetWindowLongPtrA(g_hwnd, GWL_STYLE, (st & ~(LONG_PTR)WS_OVERLAPPEDWINDOW) | WS_POPUP | WS_VISIBLE);
    if (IsIconic(g_hwnd)) ShowWindow(g_hwnd, SW_RESTORE);
    SetWindowPos(g_hwnd, kind == DM_EXCLUSIVE ? HWND_TOPMOST : HWND_TOP, rect[0], rect[1], rect[2] - rect[0], rect[3] - rect[1],
                 SWP_FRAMECHANGED | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
}
static void w_minimize(void *u) {
    (void)u;
    SetWindowPos(g_hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    ShowWindow(g_hwnd, SW_MINIMIZE);
}
static void w_log(void *u, const char *msg) { (void)u; fprintf(stderr, "[display] %s\n", msg); }
static const dm_ops g_dm_ops = {NULL, w_monitor, w_desktop, w_enum, w_set_mode, w_place, w_minimize, w_log};

/* the desktop mode back however the process ends (Windows also drops a
 * CDS_FULLSCREEN mode when its process exits; this covers the rest) */
static void dm_restore_now(void) {
    if (g_dm.changed) dm_restore(&g_dm, &g_dm_ops);
}
static LONG WINAPI dm_crash_filter(EXCEPTION_POINTERS *e) {
    if (g_dm.changed) ChangeDisplaySettingsExA(g_dm.dev, NULL, NULL, 0, NULL);
    return g_prev_filter ? g_prev_filter(e) : EXCEPTION_CONTINUE_SEARCH;
}
static BOOL WINAPI dm_ctrl_handler(DWORD t) {
    (void)t;
    if (g_dm.changed) ChangeDisplaySettingsExA(g_dm.dev, NULL, NULL, 0, NULL);
    return FALSE;
}

static void dm_apply_options(void) {
    if (!g_hwnd || g_window_wanted != 1) return;   /* headless: no window, no display change */
    int fw = (g_hostopt.fullscreen_res >> 16) & 0xFFFF, fh = g_hostopt.fullscreen_res & 0xFFFF;
    int prev = g_dm.cur;
    int now = dm_apply(&g_dm, &g_dm_ops, g_hostopt.display_mode, fw, fh, g_hostopt.fullscreen_refresh);
    int w = 0, h = 0, hz = 0;
    display_current(&w, &h, &hz);
    if (g_dm.unchanged) {
        /* the same mode again (a preset or the menu re-applying it): the
         * window and the swapchain are left alone.  v0.7.4 re-placed the
         * borderless window over itself and recreated the swapchain: the
         * screen stayed black until alt-tab */
        fprintf(stderr, "[display] %s, %dx%d: already in effect, nothing changed\n", dm_mode_names[now], w, h);
        return;
    }
    if (now != prev || now != DM_WINDOWED) fprintf(stderr, "[display] %s, %dx%d\n", dm_mode_names[now], w, h);
    /* a real change: a new swapchain at the new size and a full repaint */
    if (g_vk_present == 1) pvr_vk_window_resized();
    RedrawWindow(g_hwnd, NULL, NULL, RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
}

int display_list_modes(dm_mode *out, int cap, dm_mode *desktop) {
    if (!g_hwnd) return 0;
    char dev[64];
    dm_mode cur;
    int rect[4];
    if (!w_monitor(NULL, dev, sizeof dev, &cur, rect)) return 0;
    if (desktop && !dm_win_current(dev, 1, desktop)) *desktop = cur;
    return dm_sort_unique(out, dm_win_enum(dev, out, cap));
}
void display_request_apply(void) { InterlockedExchange(&g_dm_request, 1); }
void display_toggle_fullscreen(void) {
    if (!g_hwnd) return;   /* headless */
    int last = g_hostopt.fullscreen_mode == DM_EXCLUSIVE ? DM_EXCLUSIVE : DM_BORDERLESS;
    g_hostopt.display_mode = dm_toggle(g_hostopt.display_mode, &last);
    g_hostopt.fullscreen_mode = last;
    hostopt_save();
    display_request_apply();
}
int display_current(int *out_w, int *out_h, int *hz) {
    *out_w = *out_h = 0;
    if (hz) *hz = 0;
    if (!g_hwnd) return DM_WINDOWED;
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    *out_w = rc.right - rc.left;
    *out_h = rc.bottom - rc.top;
    if (hz) {
        char dev[64];
        dm_mode cur;
        int rect[4];
        if (w_monitor(NULL, dev, sizeof dev, &cur, rect)) *hz = cur.hz;
    }
    return g_dm.cur;
}
double display_refresh(void) {
    char dev[64];
    dm_mode cur;
    int rect[4];
    double hz = 0.0;
    if (!g_hwnd || !w_monitor(NULL, dev, sizeof dev, &cur, rect)) return 0.0;
    if (!dm_win_refresh(dev, &hz)) hz = dm_refresh_listed(cur.hz);
    return hz;
}
int display_window_monitor(double *hz, int *primary, int *exclusive) {
    *hz = 0.0;
    *primary = *exclusive = 0;
    if (!g_hwnd) return 0;
    /* the display clock's thread: MonitorFromWindow / GetMonitorInfo are
     * safe off the window's thread; g_dm.cur is a whole int written by the
     * emulation thread (a stale read only delays the change by one sample) */
    HMONITOR mon = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    if (mon && GetMonitorInfoA(mon, &mi)) *primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    *exclusive = g_dm.cur == DM_EXCLUSIVE;
    *hz = display_refresh();
    return 1;
}

static int g_paint_slot = -1;   /* the slot window_present showed last (the software renderer's picture), else -1 */
static void paint(HDC dc) {
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    int cw = rc.right - rc.left, ch = rc.bottom - rc.top;
    if (cw <= 0 || ch <= 0) return;
    if (!g_scan_ok || !g_scan) {
        FillRect(dc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
        return;
    }
    /* the software renderer's slot picture (widescreen) at its aspect, else
     * the native scan-out at 4:3; letterboxed */
    int pw = g_scan_w, ph = g_scan_h;
    const uint32_t *pic = soft_slot_pic(g_paint_slot, &pw, &ph);
    float aspect = 4.f / 3.f;
    if (pic) aspect = soft_slot_aspect(g_paint_slot);
    else { pic = g_scan; pw = g_scan_w; ph = g_scan_h; }
    int dw = cw, dh = (int)((float)cw / aspect + 0.5f);
    if (dh > ch) { dh = ch; dw = (int)((float)ch * aspect + 0.5f); }
    int dx = (cw - dw) / 2, dy = (ch - dh) / 2;
    RECT bars[4] = {{0, 0, cw, dy}, {0, dy + dh, cw, ch}, {0, dy, dx, dy + dh}, {dx + dw, dy, cw, dy + dh}};
    for (int i = 0; i < 4; i++)
        if (bars[i].right > bars[i].left && bars[i].bottom > bars[i].top)
            FillRect(dc, &bars[i], (HBRUSH)GetStockObject(BLACK_BRUSH));
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = pw;
    bi.bmiHeader.biHeight = -ph;   /* top-down */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    SetStretchBltMode(dc, COLORONCOLOR);
    const void *bits = pic;
    int gx = g_present_gamma;
    if (gx != GAMMA_DEFAULT) {   /* the display gamma on a copy (hostopt_gamma_lut; 1.00: the picture as is) */
        static uint32_t *gbuf;
        static size_t gcap;
        static uint8_t lut[256];
        static int lut_g = -1;
        size_t n = (size_t)pw * (size_t)ph;
        if (n > gcap) {
            uint32_t *nb = (uint32_t *)realloc(gbuf, n * 4);
            if (nb) { gbuf = nb; gcap = n; }
        }
        if (n <= gcap) {
            if (lut_g != gx) { hostopt_gamma_lut(gx, lut); lut_g = gx; }
            for (size_t i = 0; i < n; i++) {
                uint32_t c = pic[i];
                gbuf[i] = (c & 0xFF000000u) | (uint32_t)lut[c >> 16 & 255] << 16 | (uint32_t)lut[c >> 8 & 255] << 8 | lut[c & 255];
            }
            bits = gbuf;
        }
    }
    StretchDIBits(dc, dx, dy, dw, dh, 0, 0, pw, ph, bits, &bi, DIB_RGB_COLORS, SRCCOPY);
    overlay_gdi_paint(dc, cw, ch);   /* hostopt.h: the menu, without Vulkan */
}

static double now_ms_(void) {
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}
/* the program a WM_ACTIVATEAPP FALSE hands the focus to (lParam: the thread
 * of the window being activated): 1 if another process, 0 if a window of
 * this one; `who` names it (exe, pid, thread, foreground window) for the log */
static int focus_owner(DWORD tid, char *who, size_t cap) {
    DWORD pid = 0;
    HANDLE th = tid ? OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid) : NULL;
    if (th) { pid = GetProcessIdOfThread(th); CloseHandle(th); }
    char exe[MAX_PATH] = "?";
    if (pid) {
        HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (ph) {
            DWORD n = sizeof exe;
            if (!QueryFullProcessImageNameA(ph, 0, exe, &n)) snprintf(exe, sizeof exe, "?");
            CloseHandle(ph);
        }
    }
    const char *base = strrchr(exe, '\\');
    base = base ? base + 1 : exe;
    HWND fg = GetForegroundWindow();
    char cls[96] = "", title[96] = "";
    DWORD fpid = 0;
    if (fg) {
        GetClassNameA(fg, cls, sizeof cls);
        GetWindowTextA(fg, title, sizeof title);
        GetWindowThreadProcessId(fg, &fpid);
    }
    int ours = pid ? pid == GetCurrentProcessId() : (fg && fpid == GetCurrentProcessId());
    snprintf(who, cap, "%s (pid %lu, thread %lu%s; foreground window \"%s\" class %s of pid %lu)", base,
             (unsigned long)pid, (unsigned long)tid, ours ? ", this process" : "", title, cls, (unsigned long)fpid);
    return !ours;
}
static int foreground_ours(void) {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    return fg && pid == GetCurrentProcessId();
}

/* Pad-only play never resets the Windows idle timer, so the display and the
 * system are kept awake while the game is played (ES_CONTINUOUS lasts until
 * changed).  Not while it is paused in Settings, minimised or in the
 * background: a player who walked away from a paused game, or switched to
 * another program, gets the screen saver and sleep as usual (review round 2
 * N11).  Checked once per presented picture (also while paused). */
static int g_awake = -1;
static void awake_update(int want) {
    if (want == g_awake) return;
    g_awake = want;
    SetThreadExecutionState(want ? ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED : ES_CONTINUOUS);
}

/* The console closed or Ctrl+C (logfile.c's handler, another thread): the
 * emulation thread exits at its next picture, through exit(), so the
 * settings, the display mode, the log and the console's quick edit mode are
 * all put back by the usual exit handlers (round-1 review: a console close
 * ran none of them). */
static volatile LONG g_quit_request;
static void request_quit(void) { InterlockedExchange(&g_quit_request, 1); }
static void quit_if_requested(void) {
    if (!g_quit_request) return;
    fprintf(stderr, "[pvr] console closed or Ctrl+C: exiting\n");
    overlay_save_if_dirty();
    fflush(NULL);
    exit((int)0xC000013A);   /* STATUS_CONTROL_C_EXIT: what the default handler's exit gave */
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    /* Alt+Enter: windowed <-> the last fullscreen mode (before the overlay, so it works with the menu open) */
    if (msg == WM_SYSKEYDOWN && wp == VK_RETURN && (lp & (1 << 29))) {
        if (!(lp & (1 << 30))) {   /* not on auto-repeat */
            overlay_display_toggling();   /* a display change waiting for Keep: see overlay.cpp */
            display_toggle_fullscreen();
        }
        kbm_suppress_key(VK_RETURN);   /* not also Enter's binding (Action) */
        return 0;
    }
    /* Alt or F10 tapped alone (or LAlt bound to Walk and let go) would enter
     * the window menu's modal loop: game, picture and sound would stop until
     * Esc or a click.  The window has no menu bar; Alt+F4 (SC_CLOSE) and
     * Alt+Enter (above) are not affected.  WM_SYSCHAR: no beep for Alt+key. */
    if (msg == WM_SYSCOMMAND && (wp & 0xFFF0) == SC_KEYMENU) return 0;
    if (msg == WM_SYSCHAR) return 0;
    if (msg == 0x004D /* WM_KEYF1 (TranslateMessage) */ || msg == WM_HELP) return TRUE;   /* F1 is Settings, never Windows help */
    switch (msg) {
    case WM_ACTIVATEAPP:   /* exclusive mode: the desktop mode back while another program is active */
        /* logged in every display mode: a focus change in a borderless window
         * changes the composition (the swapchain may report suboptimal, see
         * pvr_vk.c suboptimal), and stalls right after one are told apart by
         * the vblank on this line */
        if (wp) {
            int was = g_dm.suspended;
            fprintf(stderr, "[display] focus back (%s) at vblank %llu\n", dm_mode_names[g_dm.cur], (unsigned long long)g_vblanks);
            dm_activate(&g_dm, &g_dm_ops, 1);
            if (was && g_vk_present == 1) pvr_vk_window_resized();
        } else {
            char who[512];
            int other = focus_owner((DWORD)lp, who, sizeof who);
            fprintf(stderr, "[display] focus lost (%s) at vblank %llu to %s\n", dm_mode_names[g_dm.cur],
                    (unsigned long long)g_vblanks, who);
            dm_focus_lost(&g_dm, &g_dm_ops, other, who, now_ms_());
        }
        break;
    case WM_DPICHANGED:    /* moved to a monitor with another scale (windowed): the suggested size */
        if (g_dm.cur == DM_WINDOWED) {
            const RECT *r = (const RECT *)lp;
            SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    }
    if (overlay_wndproc(h, msg, wp, lp)) return 0;   /* hostopt.h: F1 and the open menu */
    if (kbm_wndproc(h, msg, wp, lp)) return 0;       /* kbm.c: raw mouse, the cursor capture */
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (g_vk_present == 2) pvr_d3d11_present(h, NULL, 0, 0, 4.f / 3.f, g_vsync);   /* the last picture again */
        else if (g_vk_present != 1) paint(dc);   /* the swapchain repaints at the next vblank */
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_KEYDOWN:   /* save states (savestate.c): F5 save, F9 load, Shift+F9 the quick-save backups */
        if (wp == VK_F5 || wp == VK_F9) {
            /* not on key auto-repeat: a held F5 queued 2-3 saves, the later
             * ones waiting for the first one's writer (70 ms stalls, underruns) */
            if (!(lp & (1 << 30)) && sh4rt_ss_quick_allowed()) {   /* quick_saves off: only the message */
                if (wp == VK_F9 && GetKeyState(VK_SHIFT) < 0) sh4rt_ss_load_backup(0);
                else sh4rt_ss_request(wp == VK_F9, NULL, 0);
            }
            return 0;
        }
        if (wp == VK_F12) {   /* bug report (bugreport.c); not on key auto-repeat */
            if (!(lp & (1 << 30))) bugreport_request("F12");
            return 0;
        }
        break;
    case WM_SIZE:
        if (g_vk_present == 1) pvr_vk_window_resized();
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_ENDSESSION:   /* Windows shutting down or signing out: the process ends after this, no exit handlers */
        if (wp) {
            overlay_save_if_dirty();
            dm_restore_now();
            fprintf(stderr, "[pvr] the Windows session is ending\n");
            fflush(NULL);
        }
        return 0;
    case WM_DESTROY:
        overlay_save_if_dirty();   /* closed with Settings open: its changes are kept (review round 2 N5) */
        awake_update(0);
        dm_restore_now();
        fprintf(stderr, "[pvr] window closed: exiting\n");
        fflush(NULL);
        exit(g_stopped ? WD_EXIT_CODE : 0);
    }
    return DefWindowProcA(h, msg, wp, lp);
}

/* the window's title: STILLBLEED for Illbleed; D2 shows its play-test version
 * (cmake/version.cmake: "Yuki no Hi 0.1.0+<commit>") */
static const char *title_name(void) {
    static char t[96];
    if (!t[0]) {
        const game_text *gt = game_text_get();
        if (gt->window_title) snprintf(t, sizeof t, "%s", gt->window_title);
        else snprintf(t, sizeof t, "%s %s", gt->product, stillbleed_version);
    }
    return t;
}

/* A size x size HICON of a 32x32 RGBA icon, nearest-neighbour, with its
 * alpha (D2's window icon: no resource, the game's own picture from the
 * player's boot file); NULL on failure.  Kept for the window's life. */
static HICON icon_from_rgba(const uint8_t *rgba32, int size) {
    if (size < 16) size = 16;
    if (size > 256) size = 256;
    uint8_t *px = (uint8_t *)malloc((size_t)size * (size_t)size * 4);
    if (!px) return NULL;
    saveicon_scale(rgba32, size, px);
    BITMAPV5HEADER bi;
    memset(&bi, 0, sizeof bi);
    bi.bV5Size = sizeof bi;
    bi.bV5Width = size;
    bi.bV5Height = -size;   /* top-down */
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;
    void *bits = NULL;
    HDC dc = GetDC(NULL);
    HBITMAP color = CreateDIBSection(dc, (BITMAPINFO *)&bi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, dc);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, NULL);
    HICON h = NULL;
    if (color && bits && mask) {
        uint8_t *d = (uint8_t *)bits;
        for (int i = 0; i < size * size; i++) {   /* RGBA -> BGRA */
            d[i * 4 + 0] = px[i * 4 + 2];
            d[i * 4 + 1] = px[i * 4 + 1];
            d[i * 4 + 2] = px[i * 4 + 0];
            d[i * 4 + 3] = px[i * 4 + 3];
        }
        ICONINFO ii;
        memset(&ii, 0, sizeof ii);
        ii.fIcon = TRUE;
        ii.hbmMask = mask;
        ii.hbmColor = color;
        h = CreateIconIndirect(&ii);
    }
    if (color) DeleteObject(color);
    if (mask) DeleteObject(mask);
    free(px);
    return h;
}

static void window_create(void) {
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    /* the game's VMU save icon, resource 101: setup embeds it from the
     * player's disc (tools/setup/vmuicon.c); without it Windows' default */
    wc.hIcon = LoadIconA(wc.hInstance, MAKEINTRESOURCEA(101));
    if (!wc.hIcon) wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    wc.lpszClassName = "STILLBLEEDWindow";
    RegisterClassA(&wc);
    /* per-monitor DPI awareness (Windows 10 1703+; older: unaware, as before) */
    typedef BOOL(WINAPI * set_ctx_fn)(HANDLE);
    typedef UINT(WINAPI * dpi_fn)(HWND);
    HMODULE u32 = GetModuleHandleA("user32.dll");
    set_ctx_fn set_ctx = u32 ? (set_ctx_fn)(void *)GetProcAddress(u32, "SetProcessDpiAwarenessContext") : NULL;
    dpi_fn get_dpi = u32 ? (dpi_fn)(void *)GetProcAddress(u32, "GetDpiForWindow") : NULL;
    int aware = set_ctx && set_ctx((HANDLE)-4 /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */);
    RECT r = {0, 0, (LONG)(640.f * pvr_wide_factor() + 0.5f), 480};   /* widescreen: as wide as the picture */
    if (g_vk) {   /* show off the internal resolution a little */
        r.bottom = 720;
        r.right = (LONG)(960.f * pvr_wide_factor() + 0.5f);
    }
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    g_hwnd = CreateWindowExA(0, wc.lpszClassName, title_name(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                             r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
    if (!g_hwnd) { g_window_failed = 1; fprintf(stderr, "[pvr] cannot create the window\n"); return; }
    {   /* the icon at the taskbar's and the title bar's sizes (Alt+Tab, taskbar) */
        HICON big = (HICON)LoadImageA(wc.hInstance, MAKEINTRESOURCEA(101), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
                                      GetSystemMetrics(SM_CYICON), 0);
        HICON sml = (HICON)LoadImageA(wc.hInstance, MAKEINTRESOURCEA(101), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                      GetSystemMetrics(SM_CYSMICON), 0);
        if (game_text_get()->window_icon_from_save && saveicon_rgba()) {   /* D2: its VMU save icon, read from the boot file */
            HICON b = icon_from_rgba(saveicon_rgba(), GetSystemMetrics(SM_CXICON));
            HICON s = icon_from_rgba(saveicon_rgba(), GetSystemMetrics(SM_CXSMICON));
            if (b) big = b;
            if (s) sml = s;
        }
        if (big) SendMessageA(g_hwnd, WM_SETICON, ICON_BIG, (LPARAM)big);
        if (sml) SendMessageA(g_hwnd, WM_SETICON, ICON_SMALL, (LPARAM)sml);
    }
    UINT dpi = aware && get_dpi ? get_dpi(g_hwnd) : 96;
    RECT c = {0, 0, (LONG)(640.f * pvr_wide_factor() + 0.5f), 480};
    if (g_vk) { c.bottom = 720; c.right = (LONG)(960.f * pvr_wide_factor() + 0.5f); }
    c.right = MulDiv(c.right, (int)dpi, 96);
    c.bottom = MulDiv(c.bottom, (int)dpi, 96);
    /* a wide aspect on a narrower screen (21:9 / 32:9 chosen on a 16:9
     * monitor), or a tall one on a short screen (4:3 at 150% on 1080p: 1080
     * high in a ~1030-high work area): at most 90% of the work area's width
     * and height, the same shape, centred */
    int fit = 0;
    MONITORINFO mi;
    mi.cbSize = sizeof mi;
    HMONITOR mon = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST);
    int have_mi = mon && GetMonitorInfoA(mon, &mi);
    LONG ww = have_mi ? (mi.rcWork.right - mi.rcWork.left) * 9 / 10 : 0;
    LONG wh = have_mi ? (mi.rcWork.bottom - mi.rcWork.top) * 9 / 10 : 0;
    if (ww > 0 && c.right > ww) {
        c.bottom = (LONG)((double)c.bottom * ww / c.right + 0.5);
        c.right = ww;
        fit = 1;
    }
    if (wh > 0 && c.bottom > wh) {
        c.right = (LONG)((double)c.right * wh / c.bottom + 0.5);
        c.bottom = wh;
        fit = 1;
    }
    if (dpi > 96 || fit) {   /* the same size on screen as without DPI awareness */
        typedef BOOL(WINAPI * adj_fn)(LPRECT, DWORD, BOOL, DWORD, UINT);
        adj_fn adj = (adj_fn)(void *)GetProcAddress(u32, "AdjustWindowRectExForDpi");
        if (adj) adj(&c, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
        else AdjustWindowRect(&c, WS_OVERLAPPEDWINDOW, FALSE);
        int w = c.right - c.left, h = c.bottom - c.top;
        if (fit)
            SetWindowPos(g_hwnd, NULL, mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - w) / 2,
                         mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - h) / 2, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        else
            SetWindowPos(g_hwnd, NULL, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    g_dm.cur = DM_WINDOWED;
    atexit(dm_restore_now);
    g_prev_filter = SetUnhandledExceptionFilter(dm_crash_filter);
    SetConsoleCtrlHandler(dm_ctrl_handler, TRUE);
    kbm_console_window_init();   /* asked once here: never again from a pad poll (kbm.c) */
    ShowWindow(g_hwnd, SW_SHOW);
    SetForegroundWindow(g_hwnd);
    /* No input method for the game window: with a CJK IME active, WASD would
     * open a composition box over the game (the keys are read with
     * GetAsyncKeyState; the menus take no text).  imm32 is loaded here, not
     * linked: the runtime library's link line has no imm32. */
    {
        typedef BOOL(WINAPI * imm_assoc_fn)(HWND, void *, DWORD);
        HMODULE imm = LoadLibraryA("imm32.dll");
        imm_assoc_fn assoc = imm ? (imm_assoc_fn)(void *)GetProcAddress(imm, "ImmAssociateContextEx") : NULL;
        if (assoc) assoc(g_hwnd, NULL, 0);   /* NULL context, no flags: the window has none */
    }
    /* Pad-only play never resets the Windows idle timer: keep the display
     * and the system awake while the game window exists (this thread owns it
     * and runs until exit; ES_CONTINUOUS lasts until then).  Headless runs
     * never get here. */
    awake_update(1);
    sh4rt_ss_set_interactive(1);
    fprintf(stderr, "[pvr] window created (ILLBLEED_WINDOW=0 for headless), DPI %u%s\n", dpi, aware ? " (per-monitor aware)" : "");
    stallwatch_play_session();
    if (g_hostopt.display_mode != DM_WINDOWED) dm_apply_options();
    QueryPerformanceCounter(&g_title_t0);
}

static void window_pump(void) {
    MSG m;
    while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
}

static void window_present(int slot);

/* The Settings screen is open (overlay_pauses): the game is paused.  This
 * (the emulation) thread stays here, so no guest code runs and no guest time
 * passes; the window keeps pumping, and the last picture is presented with
 * the menu over it about once a field.  The host audio is told (the queue
 * runs dry and fades, not counted as underruns), the motors stop, and real-
 * time pacing restarts afterwards (spg_pace_rebase).  Headless runs never
 * pause: the click tests and scripts need the vblanks. */
static void pause_arm(void);
static void pause_disarm(void);
/* The GPU warm-up at the end of a pause (pvr_vk_warm_up): ILLBLEED_GPU_WARMUP
 * = the most milliseconds it may take (default WARMUP_MS, 0 off).  Still
 * inside the pause: the audio is held and no guest time passes, so the only
 * effect is the picture staying still that much longer. */
#define WARMUP_MS 400
static double warmup_budget(void) {
    static double ms = -1;
    if (ms < 0) {
        const char *e = getenv("ILLBLEED_GPU_WARMUP");
        ms = e && *e ? atof(e) : WARMUP_MS;
        if (ms < 0) ms = 0;
        if (ms > 5000) ms = 5000;
    }
    return ms;
}
static void warmup_tick(void) {
    if (g_hwnd) window_pump();
}
static double qpc_ms(void) {
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}
static double g_pause_t0;
static unsigned g_pause_count;   /* pauses so far: pvr_vblank's slow-vblank timing skips a vblank with one */
static void pause_begin(const char *why) {
    g_pause_count++;
    pause_disarm();
    g_pause_t0 = qpc_ms();
    audio_out_hold(1);
    g_paused = 1;
    picstrip_set_paused(1);   /* the strip keeps the pictures from before the pause */
    maple_input_motors_off();
    if (g_vk) pvr_vk_retire_quiet();   /* buffers held since a growth: freed while paused (their free stalls the driver) */
    fprintf(stderr, "[pvr] paused (%s) at vblank %llu\n", why, (unsigned long long)g_vblanks);
}
static void pause_end(int slot) {
    double secs = (qpc_ms() - g_pause_t0) / 1000.0;
    /* left for a save, a load or a bug report the game runs on for: the
     * pause that follows may wait for a GPU picture */
    if (g_hwnd && (sh4rt_ss_pending() || bugreport_busy())) pause_arm();
    if (g_vk && warmup_budget() > 0) {
        char wu[256];
        if (g_hwnd) window_present(slot);   /* the picture without the menu while the GPU warms up */
        if (pvr_vk_warm_up(warmup_budget(), warmup_tick, wu, sizeof wu) > 0 || wu[0])
            fprintf(stderr, "[pvr] GPU warm-up after the pause: %s\n", wu);
    }
    g_paused = 0;
    picstrip_set_paused(0);
    g_audio_hold_left = 3;   /* released a few vblanks on, as after a mode change (audio_hold_vblank) */
    spg_pace_rebase();
    fprintf(stderr, "[pvr] resumed after %.1f s\n", secs);
}
static int g_thumb_slot;   /* pvr_thumb_grab's picture (defined there) */
static void settings_pause(sh4_ctx *c, int slot) {
    g_thumb_slot = slot;   /* the picture under the menu: a quick save made from it shows that */
    pause_begin("Settings open");
    while (g_hwnd && overlay_pauses()) {
        Sleep(15);
        window_pump();
        if (!g_hwnd) break;
        overlay_paused_frame(c, g_hwnd, g_vk_present);
        if (g_hwnd) window_present(slot);
    }
    pause_end(slot);
}
/* ILLBLEED_TEST_PAUSE=<seconds>@<vblank>[,<seconds>@<vblank>...] (headless
 * runs; measurements): at that vblank of this process (counted from 1, as
 * ILLBLEED_EXIT_AFTER_VBLANKS) the emulation thread pauses as for the
 * Settings screen, with nothing drawn meanwhile, and resumes through the
 * same path (GPU warm-up, audio hold, pacing rebase).  Host-only: guest
 * state is the same as without it, only real time passes. */
#define TEST_PAUSES 16
static void test_pause_vblank(int slot) {
    static int parsed, n;
    static uint64_t at[TEST_PAUSES], local;
    static double secs[TEST_PAUSES];
    if (!parsed) {
        parsed = 1;
        const char *e = getenv("ILLBLEED_TEST_PAUSE");
        while (e && *e && n < TEST_PAUSES) {
            char *end;
            double s = strtod(e, &end);
            if (end == e || *end != '@') break;
            uint64_t v = strtoull(end + 1, &end, 10);
            if (s > 0 && v > 0) { secs[n] = s; at[n] = v; n++; }
            e = *end == ',' ? end + 1 : "";
        }
        if (n) fprintf(stderr, "[pvr] ILLBLEED_TEST_PAUSE: %d pause(s)\n", n);
    }
    if (!n) return;
    local++;
    for (int i = 0; i < n; i++) {
        if (at[i] != local) continue;
        char why[64];
        snprintf(why, sizeof why, "ILLBLEED_TEST_PAUSE %.1f s", secs[i]);
        pause_begin(why);
        Sleep((DWORD)(secs[i] * 1000.0));
        pause_end(slot);
    }
}

/* Aspect auto (pvr_wide_auto): the client area's aspect (in fullscreen the
 * monitor's mode), applied once it has held for AUTO_SETTLE_VBLANKS (a
 * window being dragged to a new size, or a mode switch passing through
 * other sizes, changes the 3D projection once, not every vblank).  A
 * minimised window keeps the last one. */
#define AUTO_SETTLE_VBLANKS 12
static void window_auto_aspect(void) {
    static float cand;
    static int stable;
    RECT rc;
    if (!pvr_wide_auto() || !g_hwnd || IsIconic(g_hwnd) || !GetClientRect(g_hwnd, &rc)) { stable = 0; return; }
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    float want = dm_auto_wide(w, h);
    if (!(want >= 1.f) || fabsf(want / pvr_wide_factor() - 1.f) < 1e-4f) { stable = 0; return; }
    if (want != cand) { cand = want; stable = 0; }
    if (++stable >= AUTO_SETTLE_VBLANKS) {
        stable = 0;
        pvr_wide_auto_output(w, h);
    }
}

void display_aspect_auto_now(void) {
    int w = 0, h = 0;
    RECT rc;
    if (!pvr_wide_auto()) return;
    if (g_hwnd && !IsIconic(g_hwnd) && GetClientRect(g_hwnd, &rc)) { w = rc.right - rc.left; h = rc.bottom - rc.top; }
    if (w <= 0 || h <= 0) {   /* before the window, headless: ILLBLEED_OUTPUT_SIZE, else the primary display */
        const char *os = getenv("ILLBLEED_OUTPUT_SIZE");
        if (!(os && dm_parse_res(os, &w, &h) && w > 0)) {
            dm_mode m;
            w = h = 0;
            if (dm_win_current(NULL, 0, &m)) { w = m.w; h = m.h; }
        }
    }
    pvr_wide_auto_output(w, h);
}

static void window_present(int slot) {
    int done = 0;
    quit_if_requested();
    awake_update(!g_paused && foreground_ours() && !IsIconic(g_hwnd));
    audio_hold_vblank();
    if (InterlockedExchange(&g_dm_request, 0)) dm_apply_options();
    if (g_dm.pending && dm_tick(&g_dm, &g_dm_ops, foreground_ours(), now_ms_()) && g_vk_present == 1)
        pvr_vk_window_resized();
    window_auto_aspect();
    if (g_vk) {   /* the automatic internal resolution follows the picture's on-screen size */
        RECT rc;
        GetClientRect(g_hwnd, &rc);
        pvr_vk_set_output((uint32_t)(rc.right - rc.left), (uint32_t)(rc.bottom - rc.top));
    }
    g_vsync = g_hostopt.vsync;
    /* the presenters in order (rendersel.h): the Vulkan swapchain with the
     * Vulkan renderer, then Direct3D 11, then GDI; each one that cannot
     * present to this window is dropped for the rest of the run */
    static int order[3], norder = -1, oi;
    if (norder < 0) {
        norder = rsel_presenters(g_present_req, g_vk != NULL, order);
        if (g_present_req == PRESENT_VULKAN && !g_vk)
            fprintf(stderr, "[pvr] ILLBLEED_PRESENT=vulkan: no Vulkan renderer (%s)\n", rsel_why_text(g_rsel_why));
    }
    /* video off (FB_R_CTRL disabled or VO_CONTROL blanking: boot, mode
     * changes): show black, as the GDI path does, not the last picture */
    static uint32_t *black;
    if (!black) {
        black = (uint32_t *)malloc(640u * 480u * 4u);
        if (black) for (size_t i = 0; i < 640u * 480u; i++) black[i] = 0xFF000000u;
    }
    const uint32_t *pic = g_scan_ok ? g_scan : black;
    int pw = g_scan_ok ? g_scan_w : black ? 640 : 0, ph = g_scan_ok ? g_scan_h : black ? 480 : 0;
    while (!done && oi < norder) {
        int p = order[oi], code = 0;
        if (p == PRESENT_VULKAN && g_vk) {
            static int fse_env_read;   /* focus-stall fix: no full-screen exclusive outside exclusive mode */
            static const char *fse_env;
            if (!fse_env_read) { fse_env = getenv("ILLBLEED_VK_FSE"); fse_env_read = 1; }
            pvr_vk_set_fse_disallow(dm_fse_disallow(g_dm.cur, fse_env));
            float aspect = 4.f / 3.f;
            if (slot >= 0 && g_scan_ok)   /* 640x480 is 4:3; a wider render list or widescreen widens the picture */
                aspect = slot_aspect(slot, pvr_vk_slot_wide(slot));
            static int no_sc = -1;   /* tests: ILLBLEED_TEST_VK_NO_SWAPCHAIN=1 acts as a swapchain failure */
            if (no_sc < 0) { const char *t = getenv("ILLBLEED_TEST_VK_NO_SWAPCHAIN"); no_sc = t && *t == '1'; }
            pvr_vk_present_tag(g_strip_vb, g_scan_ok && slot >= 0 ? g_strip_render : 0, g_scan_ok ? slot : -1);   /* the strip's numbers */
            done = no_sc ? 0 : pvr_vk_present(g_hwnd, g_scan_ok ? slot : -1, pic, pw, ph, aspect, g_vsync);
            code = 1;
            if (done) g_guard_presents++;
            else if (g_vk_present == 1) {   /* it worked before: this vblank with GDI, Vulkan again next time (as before) */
                HDC dc = GetDC(g_hwnd);
                if (dc) { paint(dc); ReleaseDC(g_hwnd, dc); }
                done = 1;
            } else {
                renderer_to_soft(RSEL_SOFT_NO_SWAPCHAIN);   /* the D3D11 / GDI presenters show the native picture */
                if (slot >= 0) {   /* this vblank's picture was the GPU's (g_scan not read): black once */
                    pic = black;
                    pw = black ? 640 : 0;
                    ph = black ? 480 : 0;
                    g_scan_ok = 0;
                }
            }
        } else if (p == PRESENT_D3D11) {
            /* the software renderer's picture of this slot (widescreen, its
             * scale) at its aspect, else the native scan-out at 4:3 */
            int sw, sh;
            const uint32_t *sp = g_scan_ok ? soft_slot_pic(slot, &sw, &sh) : NULL;
            if (sp) done = pvr_d3d11_present(g_hwnd, sp, sw, sh, soft_slot_aspect(slot), g_vsync);
            else done = pvr_d3d11_present(g_hwnd, pic, pw, ph, 4.f / 3.f, g_vsync);
            code = 2;
            if (done && picstrip_on()) {   /* the strip: the picture handed over (sampled, ~0.1 ms) */
                picstrip_meta m;
                strip_meta(&m, sp ? slot : -1, 'P');
                if (sp) picstrip_put_argb_scaled(sp, sw, sh, soft_slot_aspect(slot), &m);
                else picstrip_put_argb_scaled(pic, pw, ph, 4.f / 3.f, &m);
            }
        } else if (p == PRESENT_GDI) {
            g_paint_slot = g_scan_ok ? slot : -1;
            HDC dc = GetDC(g_hwnd);
            if (dc) { paint(dc); ReleaseDC(g_hwnd, dc); }
            done = 1;
            code = 0;
            if (picstrip_on()) {
                int sw, sh;
                const uint32_t *sp = soft_slot_pic(g_paint_slot, &sw, &sh);
                picstrip_meta m;
                strip_meta(&m, sp ? g_paint_slot : -1, 'P');
                if (sp) picstrip_put_argb_scaled(sp, sw, sh, soft_slot_aspect(g_paint_slot), &m);
                else picstrip_put_argb_scaled(pic, pw, ph, 4.f / 3.f, &m);
            }
        }
        if (done) {
            if (g_vk_present != code) {
                g_vk_present = code;
                fprintf(stderr, "[pvr] presenting with %s\n", pvr_presenter_text());
            }
            break;
        }
        fprintf(stderr, "[pvr] %s cannot present to the window: %s next\n", rsel_present_name(p),
                oi + 1 < norder ? rsel_present_name(order[oi + 1]) : "nothing");
        oi++;
    }
    guard_tick(1);
    LARGE_INTEGER now, f;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&f);
    double el = (double)(now.QuadPart - g_title_t0.QuadPart) / (double)f.QuadPart;
    if (el >= 1.0) {
        char t[192];
        if (!g_hostopt.perf)   /* the statistics only with the performance readout */
            snprintf(t, sizeof t, "%s", title_name());
        else if (g_vk)
            snprintf(t, sizeof t, "%s - %.1f vblank/s, %.1f renders/s - %dx%d - Vulkan %ux%s", title_name(), (double)(g_vblanks - g_title_v0) / el,
                     (double)(g_renders - g_title_r0) / el, g_scan_ok ? g_scan_w : 0, g_scan_ok ? g_scan_h : 0,
                     pvr_vk_scale(), slot >= 0 ? "" : " (native scan-out)");
        else
            snprintf(t, sizeof t, "%s - %.1f vblank/s, %.1f renders/s - %dx%d - software, %s", title_name(), (double)(g_vblanks - g_title_v0) / el,
                     (double)(g_renders - g_title_r0) / el, g_scan_ok ? g_scan_w : 0, g_scan_ok ? g_scan_h : 0,
                     g_vk_present == 2 ? "Direct3D 11" : "GDI");
        char old[192];
        if (!GetWindowTextA(g_hwnd, old, sizeof old) || strcmp(old, t)) SetWindowTextA(g_hwnd, t);
        g_title_t0 = now;
        g_title_v0 = g_vblanks;
        g_title_r0 = g_renders;
    }
}
#else
int display_list_modes(dm_mode *out, int cap, dm_mode *desktop) { (void)out; (void)cap; (void)desktop; return 0; }
void display_request_apply(void) {}
void display_toggle_fullscreen(void) {}
int display_current(int *out_w, int *out_h, int *hz) { *out_w = *out_h = 0; if (hz) *hz = 0; return DM_WINDOWED; }
double display_refresh(void) { return 0.0; }
int display_window_monitor(double *hz, int *primary, int *exclusive) { *hz = 0.0; *primary = *exclusive = 0; return 0; }
void display_aspect_auto_now(void) {}
int pvr_presenter(void) { return 0; }
const char *pvr_presenter_text(void) { return "none (no window)"; }
#endif

/* Bug reports (bugreport.h): the picture this vblank presents, without the
 * overlay: the GPU's high-resolution picture (read back, at most 1920 wide),
 * else the native scan-out */
#define REPORT_MAX_W 1920u
static void report_frame(int slot) {
    uint32_t *px = NULL, w = 0, h = 0;
    char what[96] = "";
    if (g_vk && slot >= 0 && pvr_vk_slot_size(slot, &w, &h)) {
        uint32_t dw = w, dh = h;
        if (w > REPORT_MAX_W) { dw = REPORT_MAX_W; dh = (uint32_t)((uint64_t)h * REPORT_MAX_W / w); }
        int ok = dw == w ? pvr_vk_read_slot(slot, &px, &w, &h) : pvr_vk_read_slot_scaled(slot, &px, dw, dh);
        if (ok) {
            w = dw;
            h = dh;
            for (size_t i = 0; i < (size_t)w * h; i++) {   /* RGBA8 (R low) -> 0xAARRGGBB */
                uint32_t c = px[i];
                px[i] = (c & 0xFF00FF00u) | (c & 255) << 16 | ((c >> 16) & 255);
            }
            snprintf(what, sizeof what, "the GPU picture, %ux%u (internal resolution %ux)", w, h, pvr_vk_scale());
        } else {
            free(px);
            px = NULL;
        }
    }
    int sw, sh;
    const uint32_t *sp = !px && g_scan_ok ? soft_slot_pic(slot, &sw, &sh) : NULL;
    if (sp) {   /* the software renderer's picture (widescreen, its scale), at most REPORT_MAX_W wide */
        uint32_t dw = (uint32_t)sw, dh = (uint32_t)sh;
        if (dw > REPORT_MAX_W) { dw = REPORT_MAX_W; dh = (uint32_t)((uint64_t)sh * REPORT_MAX_W / (uint32_t)sw); }
        px = (uint32_t *)malloc((size_t)dw * dh * 4);
        if (px) {
            for (uint32_t y = 0; y < dh; y++)   /* nearest pixel when reduced */
                for (uint32_t x = 0; x < dw; x++)
                    px[(size_t)y * dw + x] = sp[(size_t)((uint64_t)y * (uint32_t)sh / dh) * (uint32_t)sw + (uint64_t)x * (uint32_t)sw / dw];
            w = dw;
            h = dh;
            snprintf(what, sizeof what, "the software renderer's picture, %ux%u (internal resolution %ux)", w, h, pvr_soft_scale());
        }
    }
    if (!px && g_scan_ok && g_scan && g_scan_nw > 0 && g_scan_nh > 0) {
        w = (uint32_t)g_scan_nw;
        h = (uint32_t)g_scan_nh;
        px = (uint32_t *)malloc((size_t)w * h * 4);
        if (px) memcpy(px, g_scan, (size_t)w * h * 4);
        snprintf(what, sizeof what, "the native scan-out, %ux%u%s", w, h,
                 pvr_wide_factor() > 1.f ? " (the 4:3 centre of the widescreen picture)" : "");
    }
    /* the raw picture: the display gamma (a calibration of the player's
     * screen, like its own brightness control) is not in the screenshot, so
     * reports compare across players; settings.txt records the gamma */
    if (px && g_present_gamma != GAMMA_DEFAULT) {
        size_t n = strlen(what);
        snprintf(what + n, sizeof what - n, "; gamma %.2f not applied", g_present_gamma / 100.0);
    }
    bugreport_frame(px, (int)w, (int)h, what);
}

/* Quick-save pictures (qsmeta.h): the picture presented last (g_thumb_slot:
 * the GPU's or the software renderer's slot; -1 the native scan-out), as
 * report_frame takes it (no overlay, no display gamma), cropped to 16:9 at
 * the centre and reduced by averaging */
static int g_thumb_slot = -1; uint64_t g_thumb_vb, g_scan_vb;   /* the vblank g_thumb_slot was set at; of the last native scan */
int pvr_thumb_grab(uint32_t *out, int ow, int oh) {
    uint32_t *px = NULL, w = 0, h = 0;
    int rgba = 0;   /* px is RGBA8 (R low), else 0xAARRGGBB */
    int slot = g_thumb_slot;
    const uint32_t *src = NULL;
    /* renders in flight: the slot cannot be read back (pvr_vk_read_slot
     * fails), so the picture is completed first (emulation thread) */
    pvr_sync_reason = SYNC_STATE;
    pvr_render_sync();
    if (g_vk && slot >= 0 && pvr_vk_slot_size(slot, &w, &h) && w && h) {
        uint32_t dw = w, dh = h;
        if (w > (uint32_t)ow * 2u) { dw = (uint32_t)ow * 2u; dh = (uint32_t)((uint64_t)h * dw / w); }
        if (dw == w ? pvr_vk_read_slot(slot, &px, &w, &h) : pvr_vk_read_slot_scaled(slot, &px, dw, dh)) {
            w = dw;
            h = dh;
            src = px;
            rgba = 1;
        } else {
            free(px);
            px = NULL;
        }
    }
    int sw = 0, sh = 0;
    if (!src && g_scan_ok && (src = soft_slot_pic(slot, &sw, &sh)) != NULL) { w = (uint32_t)sw; h = (uint32_t)sh; }
    /* the native scan-out: its own size; with a GPU slot shown it is an older picture, and only when it
     * was made at the vblank of the picture presented last (a software slot that could not be read: the
     * native scan is whatever was scanned natively last, possibly minutes old; no picture then) */
    if (!src && (slot < 0 || !g_vk) && g_scan_vb == g_thumb_vb && g_scan_ok && g_scan && g_scan_nw > 0 && g_scan_nh > 0) { src = g_scan; w = (uint32_t)g_scan_nw; h = (uint32_t)g_scan_nh; }
    if (!src || w < 16 || h < 9) {
        free(px);
        return 0;
    }
    /* the 16:9 centre: a narrower picture loses rows, a wider one columns */
    double cw = w, ch = h;
    if ((double)w * 9.0 < (double)h * 16.0) ch = (double)w * 9.0 / 16.0;
    else cw = (double)h * 16.0 / 9.0;
    double x0 = ((double)w - cw) * 0.5, y0 = ((double)h - ch) * 0.5, sx = cw / ow, sy = ch / oh;
    for (int y = 0; y < oh; y++) {
        int ya = (int)(y0 + y * sy), yb = (int)(y0 + (y + 1) * sy);
        if (yb <= ya) yb = ya + 1;
        if (yb > (int)h) yb = (int)h;
        for (int x = 0; x < ow; x++) {
            int xa = (int)(x0 + x * sx), xb = (int)(x0 + (x + 1) * sx);
            if (xb <= xa) xb = xa + 1;
            if (xb > (int)w) xb = (int)w;
            uint32_t r = 0, g = 0, b = 0, n = 0;
            for (int yy = ya; yy < yb; yy++)
                for (int xx = xa; xx < xb; xx++) {
                    uint32_t p = src[(size_t)yy * w + (size_t)xx];
                    if (rgba) { r += p & 255; g += (p >> 8) & 255; b += (p >> 16) & 255; }
                    else { r += (p >> 16) & 255; g += (p >> 8) & 255; b += p & 255; }
                    n++;
                }
            if (!n) n = 1;
            out[(size_t)y * ow + x] = 0xFF000000u | (r / n) << 16 | (g / n) << 8 | (b / n);
        }
    }
    free(px);
    return 1;
}

#ifdef _WIN32
/* The picture under the paused Settings screen (v0.7.14 play-test: after an
 * F9 or F5 while paused it was the 4:3 native scan-out with the HUD cut off).
 * A state load drops the GPU pictures (pvr_display_state_io), so the first
 * one or two vblanks after it show the native 640x480 framebuffer; a save or
 * load asked for while paused runs the game just to its safe point and the
 * next vblank, and the pause then froze on that native picture.  So while the
 * GPU picture was on screen a moment ago (within PAUSE_RECENT host vblanks)
 * and this vblank shows the native scan-out, the pause waits for the next GPU
 * picture, at most PAUSE_WAIT vblanks (the game runs on with the idle pad, as
 * for a save); if none comes, the last GPU picture is held instead
 * (pause_slot).  A native picture that has been up for a while (a movie, the
 * boot screens) pauses at once. */
#define PAUSE_RECENT 30
#define PAUSE_WAIT   20
static uint64_t g_host_vb, g_last_gpu_vb;   /* host vblanks (not in save states) */
static int g_last_gpu_slot = -1, g_pause_waited;
/* The wait is armed only by what drops the GPU pictures: a state load, or a
 * save or load (or a bug report) the paused game ran on for.  A native
 * picture in ordinary play (a movie that just started) pauses at once; it
 * used to wait up to PAUSE_WAIT vblanks with the game running on behind the
 * menu (review round 2 N8). */
static uint64_t g_pause_arm_vb;
static int g_pause_armed;
static void pause_arm(void) { g_pause_armed = 1; g_pause_arm_vb = g_host_vb; }
static void pause_disarm(void) { g_pause_armed = 0; g_pause_waited = 0; }
static int gpu_picture_recent(void) {
    return g_vk && g_vk_present == 1 && g_last_gpu_slot >= 0 && g_host_vb - g_last_gpu_vb <= PAUSE_RECENT;
}
static int pause_wait_armed(void) { return g_pause_armed && g_host_vb - g_pause_arm_vb <= PAUSE_RECENT; }
static int pause_picture_ready(int slot) {
    if (slot >= 0 || !g_scan_ok || !gpu_picture_recent() || !pause_wait_armed() || g_pause_waited >= PAUSE_WAIT) {
        if (slot < 0 && g_pause_waited)
            fprintf(stderr, "[pvr] pause: no GPU picture after %d vblanks, holding the last one\n", g_pause_waited);
        else if (g_pause_waited)
            fprintf(stderr, "[pvr] pause: waited %d vblank(s) for the GPU picture\n", g_pause_waited);
        g_pause_waited = 0;
        return 1;
    }
    g_pause_waited++;
    return 0;
}
static int pause_slot(int slot) {
    if (slot >= 0 || !g_scan_ok || !gpu_picture_recent() || !pause_wait_armed() || !pvr_vk_slot_size(g_last_gpu_slot, &(uint32_t){0}, &(uint32_t){0}))
        return slot;
    return g_last_gpu_slot;
}

/* After a quick load (F9) outside Settings the same native pictures were
 * presented, a 4:3 flash in widescreen (v0.7.15 play-test): the window holds
 * the last GPU picture until the first GPU picture after the load, at most
 * LOAD_HOLD vblanks (display.h dm_hold).  Started by pvr_display_state_io
 * when a GPU picture was on screen within PAUSE_RECENT vblanks (also headless
 * with a Vulkan renderer, so ILLBLEED_DUMP_HIGH shows what would be
 * presented); a native picture that was already up (a movie) is not held. */
#define LOAD_HOLD 20
static dm_hold g_load_hold;
static void load_hold_start(void) {
    pause_arm();   /* the GPU pictures were dropped: a pause right after waits for the next one */
    dm_hold_start(&g_load_hold, g_vk && g_last_gpu_slot >= 0 && g_host_vb - g_last_gpu_vb <= PAUSE_RECENT, LOAD_HOLD);
}
static int load_hold_slot(int slot) {
    if (g_load_hold.left <= 0) return slot;
    uint32_t w, h;
    int last = g_last_gpu_slot >= 0 && pvr_vk_slot_size(g_last_gpu_slot, &w, &h) ? g_last_gpu_slot : -1;
    int ended, s = dm_hold_slot(&g_load_hold, slot >= 0 && g_scan_ok ? slot : -1, last, &ended);
    if (ended == 1)
        fprintf(stderr, "[pvr] after the load: held the last GPU picture for %d vblank(s)\n", g_load_hold.held);
    else if (ended)
        fprintf(stderr, "[pvr] after the load: no GPU picture after %d vblank(s), the native one shown\n", g_load_hold.held);
    return s >= 0 ? s : slot;
}
#endif

/* ---- The game stopped responding (watchdog.h) ----
 * The emulation stops for good: a bug report is written (its picture is the
 * last one shown), the window shows "The game stopped responding - a bug
 * report was saved to ..." over that picture and waits for the player to
 * close it (exit code WD_EXIT_CODE).  Headless: the same report, then the exit
 * once it is written. */
void overlay_stopped(const char *msg);   /* overlay.cpp: the message, until the window closes */
static void stopped_message(int done) {
    char zip[1100] = "", url[600], m[1400];
    /* Yuki no Hi 0.4.0: F9 / Shift+F9 load a quick save from here (sh4rt_ss_recover) */
    const char *quit = sh4rt_ss_available() && g_hostopt.quick_saves
                           ? "Close the window to quit, or press F9 to load your quick save (Shift+F9: a backup)."
                           : "Close the window to quit.";
    if (done && bugreport_last(zip, sizeof zip, url, sizeof url))
        snprintf(m, sizeof m, "The game stopped responding - a bug report was saved to %s. Please send it with what you "
                 "were doing. %s", zip, quit);
    else if (done)
        snprintf(m, sizeof m, "The game stopped responding - the bug report could not be written (see the log). %s", quit);
    else
        snprintf(m, sizeof m, "The game stopped responding - writing a bug report...");
    fprintf(stderr, "[watchdog] %s\n", m);
    overlay_stopped(m);
}
/* After the stop, a load (F9, Shift+F9) continues the game from a state: the
 * stop's host side back as before it.  sh4rt_ss_recover calls this just
 * before its jump to the restart point (savestate.h). */
static int g_stop_once;   /* pvr_stop_game: a second stop while the first one's report is written exits */
static int g_stop_slot = -1;
static void stopped_recover_reset(void) {
    g_stopped = 0;
    g_stop_once = 0;
    watchdog_reset(-1);   /* counting from the loaded state; the switch (ILLBLEED_WATCHDOG) as it was */
    overlay_stopped(NULL);
#ifdef _WIN32
    pause_end(g_stop_slot);   /* the audio hold, the real-time pacing */
#endif
    fprintf(stderr, "[watchdog] continuing from a loaded state\n");
}
/* ILLBLEED_TEST_STOPPED_KEY=F9 | Shift+F9 (headless tests): pressed once the
 * stop's report is written, as the player would in the window */
static void stopped_test_key(void) {
    static int sent;
    const char *e = getenv("ILLBLEED_TEST_STOPPED_KEY");
    if (sent || !e || !*e) return;
    sent = 1;
    int shift = e[0] == 'S' || e[0] == 's';
    fprintf(stderr, "[watchdog] test: %s pressed\n", shift ? "Shift+F9" : "F9");
    if (!sh4rt_ss_quick_allowed()) return;
    if (shift) sh4rt_ss_load_backup(0);
    else sh4rt_ss_request(1, NULL, 0);
}
static void stopped_loop(sh4_ctx *c, int slot) {
    g_stopped = 1;
    g_stop_slot = slot;
    sh4rt_ss_stopped();   /* a quick save still waiting for a safe point never gets one */
    stopped_message(0);
    fflush(stderr);
#ifdef _WIN32
    pause_begin("the game stopped responding");
#endif
    int done = 0;
    for (int i = 0;; i++) {
        /* the report's start (a save-state request may hold it up to 120 vblanks: they are counted on here) and the worker's result */
        if (bugreport_vblank(c, holly_raise_count(0, 3) + (uint64_t)i)) report_frame(slot);
        if (!done && !bugreport_busy()) {
            done = 1;
            stopped_message(1);
        }
        if (done && g_window_wanted != 1) stopped_test_key();
        /* F9 / Shift+F9 (the window's keys, or the test's): once the report
         * is written (its worker reads the stopped game) */
        if (done && sh4rt_ss_load_waiting()) {
            sh4rt_ss_recover(c, stopped_recover_reset);   /* returns only if the state could not be read */
            stopped_message(1);
        }
#ifdef _WIN32
        if (g_window_wanted == 1 && g_hwnd) {
            Sleep(15);
            window_pump();   /* closing the window exits (WM_DESTROY, with WD_EXIT_CODE) */
            if (g_hwnd) overlay_paused_frame(c, g_hwnd, g_vk_present);
            if (g_hwnd) window_present(slot);
            if (g_hwnd) continue;
        } else {
            Sleep(15);
        }
#else
        host_sleep_ms(15);
#endif
        if (done || i > 30000 / 15) break;   /* headless or no window: once the report is written (at most 30 s) */
    }
    fprintf(stderr, "[watchdog] exiting (%s)\n", watchdog_reason());
    fflush(NULL);
    exit(WD_EXIT_CODE);
}
/* From the translated code: no vblank to wait for, the report starts here */
void pvr_stop_game(void *ctx, const char *why) {
    sh4_ctx *c = (sh4_ctx *)ctx;
    if (g_stop_once++) { fflush(NULL); exit(WD_EXIT_CODE); }
    watchdog_set_reason(why);
    fprintf(stderr, "[watchdog] the game stopped responding at vblank %llu: %s\n", (unsigned long long)g_vblanks, why);
    char r[300];
    snprintf(r, sizeof r, "the game stopped responding: %s", why);
    bugreport_request(r);
    pvr_render_sync();
    static uint32_t regs[0x800];
    pvr_snapshot_regs(regs);
    int slot = displayed_slot(regs);
#ifdef _WIN32
    if (slot < 0 && g_last_gpu_slot >= 0) slot = g_last_gpu_slot;
#endif
    if (bugreport_vblank(c, holly_raise_count(0, 3))) report_frame(slot);
    stopped_loop(c, slot);
}


/* A slow vblank in a play session, by part: the owner's v0.7.23 session had
 * 20-30 ms in the vblank bucket ([spg] / [stall] lines; CPU, "ran" ~60%) at
 * focus losses and after bug reports, which the bucket alone could not place.
 * Logged when pvr_vblank took VB_SLOW_MS or more, outside pauses (a few
 * QueryPerformanceCounter reads per vblank otherwise). */
#ifdef _WIN32
#define VB_SLOW_MS 15.0
enum { VBM_START, VBM_SYNC, VBM_SCAN, VBM_REPORT, VBM_PUMP, VBM_OVERLAY, VBM_PRESENT, VBM_END, VBM_N };
static int64_t g_vbm[VBM_N];
static void vb_mark(int i) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    g_vbm[i] = t.QuadPart;
}
static void vb_slow_check(unsigned pauses_before) {
    if (g_window_wanted != 1 || g_pause_count != pauses_before) return;
    static double f;
    if (!f) { LARGE_INTEGER q; QueryPerformanceFrequency(&q); f = (double)q.QuadPart / 1000.0; }
    double total = (double)(g_vbm[VBM_END] - g_vbm[VBM_START]) / f;
    if (total < VB_SLOW_MS) return;
    double p[VBM_N];
    for (int i = 1; i < VBM_N; i++) p[i] = g_vbm[i] && g_vbm[i - 1] ? (double)(g_vbm[i] - g_vbm[i - 1]) / f : 0.0;
    fprintf(stderr, "[pvr] slow vblank %llu: %.1f ms = render sync for a report or dump %.1f + scan-out %.1f + report "
                    "picture %.1f + window messages %.1f + overlay %.1f + present %.1f + rest %.1f (focus %s)\n",
            (unsigned long long)g_vblanks, total, p[VBM_SYNC], p[VBM_SCAN], p[VBM_REPORT], p[VBM_PUMP], p[VBM_OVERLAY],
            p[VBM_PRESENT], p[VBM_END], foreground_ours() ? "ours" : "elsewhere");
}
#endif

void pvr_vblank(sh4_ctx *c, int odd) {
#ifdef _WIN32
    const unsigned pauses_before = g_pause_count;
    memset(g_vbm, 0, sizeof g_vbm);
    vb_mark(VBM_START);
#endif
    g_vblanks++;
    if (g_window_wanted < 0) pvr_init(c);   /* not initialised through spg_init (tests) */
    if (game_ops()->wide_vblank) game_ops()->wide_vblank(c);   /* the game's widescreen (Illbleed: ill_wide.c) */
    int stop_now = 0;
    if (!g_stopped) {   /* the game has stopped for good (watchdog.h): a report of this picture, then stopped_loop */
        char why[256];
        if (watchdog_vblank(sh4_get_sr(c), g_vblanks, g_renders, why, sizeof why)) {
            char r[300];
            snprintf(r, sizeof r, "the game stopped responding: %s", why);
            bugreport_request(r);
            stop_now = 1;
        }
    }
    int report = bugreport_vblank(c, holly_raise_count(0, 3));   /* a bug report wants this vblank's picture */
    int dumping = g_dump_dir && g_vblanks % (uint64_t)g_dump_every == 0 &&
                  g_vblanks >= g_dump_from && (g_dump_to == 0 || g_vblanks <= g_dump_to);
    /* headless: the picture strip only for tests (ILLBLEED_BUGREPORT_STRIP=1) */
    int strip_hl = g_window_wanted != 1 && picstrip_on();
    int need_scan = g_window_wanted == 1 || dumping || report || statuslog_on() || strip_hl;
    int slot = -1;
    uint64_t scan_no = 0;   /* the render whose picture is scanned out (0: unknown) */
    if (dumping || report) { pvr_sync_reason = SYNC_DUMP; pvr_render_sync(); }
#ifdef _WIN32
    vb_mark(VBM_SYNC);
#endif
    if (need_scan) {
        static uint32_t regs[0x800];
        pvr_snapshot_regs(regs);
        if (pvr_render_pending) {
            /* renders in flight: if the display shows the target of the
             * newest one whose range it overlaps (and every other one it
             * overlaps has that same target), the GPU's picture (its slot,
             * drawn after the older ones on the queue) is what gets presented
             * and nothing reads the native one; any other overlap completes
             * them all */
            pvr_scan_geom gm;
            int on = pvr_scanout_geom(regs, odd, &gm);
            uint32_t a0 = on ? gm.addr & 0x7FFFFFu : 0, a1 = on ? a0 + (uint32_t)((gm.width + gm.modulus) * gm.bpp * gm.height) : 0;
            uint32_t s_lo = 0, s_hi = 0x800000u;   /* the same in 64-bit-path offsets (for texture targets) */
            if (on && a1 > a0 && !((a0 & 0x400000u) != ((a1 - 1) & 0x400000u) || a1 > 0x800000u)) {
                s_lo = pvr_v32(a0 & ~3u) & ~7u;
                s_hi = (pvr_v32((a1 - 1) & ~3u) & ~7u) + 8;
            }
            int newest = -1, mixed = 0;
            for (int i = 0; on && i < g_pq_n; i++) {
                const pend_t *p = pend_at(i);
                /* framebuffer targets in 32-bit-path addresses, texture targets (64-bit path) by offsets */
                int ov = p->a1 == 0 ? (s_lo < p->hi && p->lo < s_hi) : (a0 < p->a1 && p->a0 < a1);
                if (!ov) continue;
                if (newest >= 0 && (p->a1 == 0 || p->a0 != pend_at(newest)->a0 || p->a1 != pend_at(newest)->a1)) mixed = 1;
                newest = i;
            }
            if (newest >= 0) {
                const pend_t *p = pend_at(newest);
                int ps = p->slot;
                if (!mixed && ps >= 0 && ps < FB_SLOTS && p->vk_ok && a0 == (p->sof & 0x7FFFFFu) && !(p->sof & 0x01000000u) &&
                    (uint32_t)gm.width == p->st.width && (uint32_t)gm.height == p->st.height) {
                    g_scan_ok = 1;
                    g_scan_w = gm.width;
                    g_scan_h = gm.height;
                    g_shown++;
                    slot = ps;
                    scan_no = p->render_no;
                    goto scanned;
                }
                pvr_sync_reason = SYNC_SCAN;
                pvr_render_sync();
            }
        }
        if (g_vk && !dumping) {
            /* the displayed slot's VRAM untouched since it was checked: its
             * GPU picture is presented, so the native scan-out and the hash
             * would only repeat the last result */
            pvr_scan_geom gm;
            if (pvr_scanout_geom(regs, odd, &gm)) {
                uint32_t addr = regs[REGI(0x005F8050u)] & 0x7FFFFFu;
                for (int i = 0; i < FB_SLOTS; i++)
                    if (g_fb[i].valid && g_fb[i].addr == addr && g_fb[i].w == (uint32_t)gm.width &&
                        g_fb[i].h == (uint32_t)gm.height && slot_untouched(i)) {
                        g_scan_ok = 1;
                        g_scan_w = gm.width;
                        g_scan_h = gm.height;
                        g_shown++;
                        slot = i;
                        scan_no = g_fb[i].used;
                        goto scanned;
                    }
            }
        }
        g_scan_ok = pvr_scanout(regs, sh4rt_vram(), odd, &g_scan, &g_scan_w, &g_scan_h);
        if (g_scan_ok) {
            g_shown++;
            g_scan_nw = g_scan_w;
            g_scan_nh = g_scan_h;
            g_scan_vb = g_vblanks;
        }
        slot = displayed_slot(regs);
        if (slot >= 0) scan_no = g_fb[slot].used;
    scanned:;
    }
    int shown = slot;   /* the picture the window presents */
#ifdef _WIN32
    vb_mark(VBM_SCAN);
    g_host_vb++;
    if (slot >= 0 && g_scan_ok) { g_last_gpu_slot = slot; g_last_gpu_vb = g_host_vb; }
    shown = load_hold_slot(slot);
#endif
    if (need_scan) {   /* a quick save's picture (pvr_thumb_grab): the last one scanned */
        g_thumb_slot = shown;
        g_thumb_vb = g_vblanks;
        /* the picture strip's numbers for this picture (picstrip.h) */
        g_strip_vb = holly_raise_count(0, 3);
        g_strip_render = shown < 0 || shown >= FB_SLOTS ? 0 : shown == slot ? scan_no : g_fb[shown].used;
    }
    if (strip_hl && need_scan) strip_headless(shown);
    if (dumping && g_scan_ok) {
        char path[1024];
        snprintf(path, sizeof path, "%s/frame_%06llu.bmp", g_dump_dir, (unsigned long long)g_vblanks);
        pvr_write_bmp(path, g_scan, g_scan_w, g_scan_h);
        if (g_dump_high && shown >= 0) dump_high(shown);
        overlay_dump(g_dump_dir, g_vblanks, slot, g_scan, g_scan_w, g_scan_h);   /* hostopt.h: ILLBLEED_OVERLAY_TEST */
    }
    if (report) report_frame(slot);
#ifdef __SWITCH__
    {   /* host_switch.c: the applet's exit request and the memory log; the screen (software renderer) */
        void switch_vblank(uint64_t vb);
        void switch_present(const uint32_t *argb, int w, int h);
        switch_vblank(g_vblanks);
        if (g_window_wanted == 1 && g_scan_ok) switch_present(g_scan, g_scan_w, g_scan_h);
    }
#endif
#ifdef _WIN32
    vb_mark(VBM_REPORT);
    if (g_window_wanted == 1 && !g_window_failed) {
        if (!g_hwnd) window_create();
        if (g_hwnd) {
            window_pump();
            vb_mark(VBM_PUMP);
            overlay_vblank(c, g_hwnd, g_vk_present);
            vb_mark(VBM_OVERLAY);
            /* fast-forward (spg_set_fast_forward, D2's cutscenes): a kept
             * render's picture once (ff_present_now), so the screen's refresh
             * does not hold the guest back and no stale buffer flickers */
            if (g_hwnd && (!spg_fast_forward() || ff_present_now(shown == slot ? scan_no : 0))) window_present(shown);
            vb_mark(VBM_PRESENT);
        }
        if (g_hwnd && overlay_pauses()) {
            if (pause_picture_ready(slot)) settings_pause(c, pause_slot(slot));
        } else {
            g_pause_waited = 0;   /* the menu closed during a wait: the next one starts afresh (N8) */
        }
    } else {
        quit_if_requested();
        audio_hold_vblank();   /* the hold a test pause took (headless never changes the display mode) */
        test_pause_vblank(shown);
#endif
        guard_tick(0);   /* ILLBLEED_VK_GUARD=1 headless (tests): the marker goes after enough renders */
        overlay_vblank(c, NULL, -1);
#ifdef _WIN32
    }
#endif
    if (statuslog_on()) statuslog_vblank(c, g_vblanks, g_renders, !g_scan_ok ? 'B' : slot >= 0 ? 'S' : 'N');
    if (stop_now) stopped_loop(c, shown);
#ifdef _WIN32
    vb_mark(VBM_END);
    vb_slow_check(pauses_before);
#endif
}

/* ---- save states (savestate.c).  The widescreen patch is in guest RAM: a
 * state saved at another widescreen factor gets the game's own value back,
 * and this run's factor is applied at the next vblank.  GPU pictures are
 * dropped (rebuilt by the next renders). ---- */
void pvr_display_state_io(ss_io *io) {
    pvr_render_sync();
    /* the game's widescreen patch (gamedesc.h wide_state_*: Illbleed's
     * ill_wide.c, D2's d2_wide.c): its factor, flag and value in three fields
     * (the same layout for every game; zeros without one) */
    const game_desc_ops *g = game_ops();
    float wide = pvr_wide_factor();
    int32_t known = 0;
    float written = 0.f;
    if (g->wide_state_get) g->wide_state_get(&wide, &known, &written);
    SS_VAR(io, g_regs);
    SS_VAR(io, g_renders);
    SS_VAR(io, g_vblanks);
    SS_VAR(io, g_shown);
    SS_VAR(io, wide);
    SS_VAR(io, known);
    SS_VAR(io, written);
    if (!ss_loading(io)) return;
    for (int i = 0; i < FB_SLOTS; i++) g_fb[i].valid = 0;
    /* a load stalls anyway: list buffers held since a growth go now (code
     * review D2-2 N3: a failed allocation, the other way out, rarely happens
     * on Windows) */
    if (g_vk) pvr_vk_retire_quiet();
#ifdef _WIN32
    load_hold_start();
#endif
    if (g->wide_state_loaded) g->wide_state_loaded(ss_ctx(io), wide, known, written);
}
