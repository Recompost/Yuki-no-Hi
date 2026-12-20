/* nogpu_stubs.c -- the Vulkan renderer's and the overlay menu's entry points
 * on a target built without them (the Switch, docs/PORTABILITY.md step 5:
 * the software renderer first; deko3d is step 6, a Switch menu later).
 * There is no Vulkan device, so pvr_init picks the software renderer; the
 * overlay's messages (toasts) go to the log. */
#ifdef __SWITCH__
#include "pvr.h"
#include "hostopt.h"

#include <stdio.h>
#include <string.h>

/* ---- Vulkan renderer (pvr_vk.c) ---- */
pvr_backend *pvr_vk_backend(void) { return NULL; }
int pvr_vk_pending(void) { return 0; }
int pvr_vk_unfinished(void) { return 0; }
int pvr_vk_finish(void) { return 1; }
const char *pvr_vk_device_name(void) { return "none"; }
void pvr_vk_set_scale(unsigned scale) { (void)scale; }
unsigned pvr_vk_scale(void) { return 1; }
unsigned pvr_vk_scale_setting(void) { return 1; }
void pvr_vk_set_output(uint32_t w, uint32_t h) { (void)w; (void)h; }
void pvr_vk_set_aa(int aa) { (void)aa; }
const char *pvr_vk_aa_status(void) { return "off"; }
void pvr_vk_set_vsync(int on) { (void)on; }
void pvr_vk_select_slot(int slot) { (void)slot; }
void pvr_vk_select_rtt(int id) { (void)id; }
uint32_t pvr_vk_rtt_serial(int id) { (void)id; return 0; }
void pvr_vk_get_rtt_stats(pvr_vk_rtt_stats *s) { memset(s, 0, sizeof *s); }
void pvr_vk_slot_dither(int si, int mode) { (void)si; (void)mode; }
int pvr_vk_dither_selftest(int mode, unsigned scale, uint32_t pad) { (void)mode; (void)scale; (void)pad; return -1; }
void pvr_vk_set_tr_order(int on) { (void)on; }
uint64_t pvr_vk_tr_order_frames(void) { return 0; }
void pvr_vk_test_oit_grow(uint32_t frags) { (void)frags; }
uint32_t pvr_vk_oit_capacity(void) { return 0; }
void pvr_vk_get_retire_stats(pvr_vk_retire_stats *s) { memset(s, 0, sizeof *s); }
void pvr_vk_retire_flush(void) {}
void pvr_vk_retire_quiet(void) {}
void pvr_vk_test_oit_overflow(unsigned n) { (void)n; }
void pvr_vk_test_oit_full(int on) { (void)on; }
void pvr_vk_last_lists(uint32_t *frags, uint32_t *longest) { if (frags) *frags = 0; if (longest) *longest = 0; }
void pvr_vk_test_redo_stats(unsigned *redos, unsigned *into_scratch) {
    if (redos) *redos = 0;
    if (into_scratch) *into_scratch = 0;
}
float pvr_vk_slot_wide(int slot) { (void)slot; return 1.0f; }
int pvr_vk_read_slot(int slot, uint32_t **rgba, uint32_t *w, uint32_t *h) {
    (void)slot; (void)rgba; (void)w; (void)h;
    return -1;
}
int pvr_vk_slot_size(int slot, uint32_t *w, uint32_t *h) { (void)slot; (void)w; (void)h; return -1; }
int pvr_vk_read_slot_scaled(int slot, uint32_t **rgba, uint32_t w, uint32_t h) {
    (void)slot; (void)rgba; (void)w; (void)h;
    return -1;
}
int pvr_vk_read_slot_presented(int slot, uint32_t **rgba, uint32_t w, uint32_t h, int gamma_x100) {
    (void)slot; (void)rgba; (void)w; (void)h; (void)gamma_x100;
    return -1;
}
int pvr_vk_gamma_selftest(int gamma_x100) { (void)gamma_x100; return -1; }
int pvr_vk_present(void *hwnd, int slot, const uint32_t *argb, int w, int h, float aspect, int vsync) {
    (void)hwnd; (void)slot; (void)argb; (void)w; (void)h; (void)aspect; (void)vsync;
    return -1;
}
void pvr_vk_present_tag(uint64_t vblank, uint64_t render, int slot) { (void)vblank; (void)render; (void)slot; }
int pvr_vk_strip_selftest(uint32_t w, uint32_t h) { (void)w; (void)h; return -1; }
void pvr_vk_window_resized(void) {}
void pvr_vk_set_fse_disallow(int on) { (void)on; }
int pvr_vk_warm_up(double budget_ms, void (*tick)(void), char *out, size_t cap) {
    (void)budget_ms; (void)tick;
    if (out && cap) out[0] = 0;
    return 0;
}
void pvr_vk_warmup_wait(void) {}
int pvr_vk_build_pipelines(char *out, size_t cap) { snprintf(out, cap, "no Vulkan renderer in this build"); return 2; }
int pvr_vk_get_handles(pvr_vk_handles *h) { memset(h, 0, sizeof *h); return 0; }
void pvr_vk_set_tex_filter(int mode) { (void)mode; }

/* ---- overlay menu (overlay.cpp) ---- */
void overlay_message(const char *msg) { fprintf(stderr, "[toast] %s\n", msg); }
void overlay_stopped(const char *msg) { fprintf(stderr, "[toast] %s\n", msg); }
void overlay_save_indicator(int loaded, const char *msg) { (void)loaded; fprintf(stderr, "[toast] %s\n", msg); }
void overlay_vblank(sh4_ctx *c, void *hwnd, int vk_present) { (void)c; (void)hwnd; (void)vk_present; }
int overlay_pauses(void) { return 0; }
void overlay_paused_frame(sh4_ctx *c, void *hwnd, int vk_present) { (void)c; (void)hwnd; (void)vk_present; }
int overlay_wndproc(void *hwnd, unsigned msg, uintptr_t wp, intptr_t lp) {
    (void)hwnd; (void)msg; (void)wp; (void)lp;
    return 0;
}
void overlay_display_toggling(void) {}
void overlay_save_if_dirty(void) {}
void overlay_gdi_paint(void *dc, int cw, int ch) { (void)dc; (void)cw; (void)ch; }
int overlay_layer(int w, int h, const uint32_t **px, int dirty[4]) {
    (void)w; (void)h; (void)px; (void)dirty;
    return 0;
}
void overlay_dump(const char *dir, uint64_t vblank, int slot, const uint32_t *scan, int sw, int sh) {
    (void)dir; (void)vblank; (void)slot; (void)scan; (void)sw; (void)sh;
}
void overlay_note_render(double ms) { (void)ms; }
void overlay_vk_present(void *cmd, void *image, uint32_t w, uint32_t h, int format) {
    (void)cmd; (void)image; (void)w; (void)h; (void)format;
}
void overlay_vk_swapchain_reset(void) {}
#endif /* __SWITCH__ */
