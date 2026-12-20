/* The Direct3D 11 presenter (pvr_d3d11.c) offscreen: on a hidden window
 * (WS_POPUP without WS_VISIBLE, never shown) with a hardware device and with
 * WARP, one frame is drawn as the presenter draws it and read back from the
 * back buffer before any Present, then compared with what it must be:
 *   1:1        640x480 into 640x480: the scan-out exactly (+-1)
 *   letterbox  640x480 into 1280x720: 960x720 in the middle, black bars
 *   area       640x480 into 160x120: the area filter (stripes average to
 *              their coverage; a bilinear reduction would give black)
 *   gamma      1.50: the scan-out through hostopt_gamma_lut
 *   overlay    a premultiplied half-transparent layer over the picture
 * WARP (part of Windows) must pass; a missing hardware device is reported
 * and not counted (a machine without a GPU driver). */
#include "pvr.h"
#include "hostopt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail, g_pass;

static int chan(uint32_t c, int s) { return (int)(c >> s & 255); }
static int near_px(uint32_t a, uint32_t b, int tol) {
    for (int s = 0; s < 24; s += 8) {
        int d = chan(a, s) - chan(b, s);
        if (d < -tol || d > tol) return 0;
    }
    return 1;
}
static void check(int ok, const char *dev, const char *what, const char *detail) {
    if (ok) g_pass++;
    else g_fail++;
    printf("%s %s: %s%s%s\n", ok ? "ok  " : "FAIL", dev, what, detail[0] ? " - " : "", detail);
}

static int run(int warp) {
    const char *kind = warp ? "WARP" : "hardware";
    char dev[256];
    const int W = 640, H = 480;
    uint32_t *pic = (uint32_t *)malloc((size_t)W * H * 4);
    uint32_t *out = (uint32_t *)malloc((size_t)1280 * 720 * 4);
    uint32_t *layer = (uint32_t *)malloc((size_t)W * H * 4);
    char d[256];
    int bad, any = 0;
    if (!pic || !out || !layer) return 0;
    /* 1:1: a busy pattern */
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) pic[y * W + x] = 0xFF000000u | (uint32_t)(x * 7 + y) % 256u << 16 | (uint32_t)(x ^ y) % 256u << 8 | (uint32_t)(y * 3) % 256u;
    if (!pvr_d3d11_selftest(warp, W, H, pic, W, H, 4.f / 3.f, GAMMA_DEFAULT, NULL, out, dev, sizeof dev)) {
        printf("note %s: no device or swapchain (%s)\n", kind, dev[0] ? dev : "D3D11CreateDevice failed");
        goto done;
    }
    any = 1;
    printf("     %s: %s\n", kind, dev);
    bad = 0;
    for (int i = 0; i < W * H; i++) bad += !near_px(out[i], pic[i], 1);
    snprintf(d, sizeof d, "%d of %d pixels differ by more than 1", bad, W * H);
    check(bad == 0, kind, "1:1 picture", bad ? d : "");
    /* letterbox: quadrants of four colours into 1280x720 */
    static const uint32_t quad[4] = {0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu};
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) pic[y * W + x] = quad[(y >= H / 2) * 2 + (x >= W / 2)];
    if (pvr_d3d11_selftest(warp, 1280, 720, pic, W, H, 4.f / 3.f, GAMMA_DEFAULT, NULL, out, dev, sizeof dev)) {
        bad = 0;
        for (int y = 0; y < 720; y++)
            for (int x = 0; x < 1280; x++) {
                uint32_t g = out[y * 1280 + x];
                if (x < 160 || x >= 1120) bad += (g & 0xFFFFFFu) != 0;   /* the bars */
                else if (x > 170 && x < 470 && y > 10 && y < 350) bad += !near_px(g, quad[0], 1);
                else if (x > 650 && x < 1110 && y > 370 && y < 710) bad += !near_px(g, quad[3], 1);
            }
        snprintf(d, sizeof d, "%d pixels wrong", bad);
        check(bad == 0, kind, "letterbox 960x720 in 1280x720, linear", bad ? d : "");
    } else check(0, kind, "letterbox", "selftest failed");
    /* area filter: one white column in four, reduced 4x */
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) pic[y * W + x] = x % 4 == 0 ? 0xFFFFFFFFu : 0xFF000000u;
    if (pvr_d3d11_selftest(warp, 160, 120, pic, W, H, 4.f / 3.f, GAMMA_DEFAULT, NULL, out, dev, sizeof dev)) {
        bad = 0;
        for (int i = 0; i < 160 * 120; i++) bad += !near_px(out[i], 0xFF404040u, 2);   /* 255 / 4 = 63.75 */
        snprintf(d, sizeof d, "%d of %d pixels are not 64 (first 0x%08X)", bad, 160 * 120, (unsigned)out[0]);
        check(bad == 0, kind, "area filter 4x", bad ? d : "");
    } else check(0, kind, "area filter", "selftest failed");
    /* gamma 1.50 */
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) pic[y * W + x] = 0xFF000000u | (uint32_t)(x % 256) << 16 | (uint32_t)(y % 256) << 8 | (uint32_t)((x + y) % 256);
    if (pvr_d3d11_selftest(warp, W, H, pic, W, H, 4.f / 3.f, 150, NULL, out, dev, sizeof dev)) {
        uint8_t lut[256];
        hostopt_gamma_lut(150, lut);
        bad = 0;
        for (int i = 0; i < W * H; i++) {
            uint32_t c = pic[i];
            uint32_t want = 0xFF000000u | (uint32_t)lut[c >> 16 & 255] << 16 | (uint32_t)lut[c >> 8 & 255] << 8 | lut[c & 255];
            bad += !near_px(out[i], want, 1);
        }
        snprintf(d, sizeof d, "%d pixels wrong", bad);
        check(bad == 0, kind, "display gamma 1.50", bad ? d : "");
    } else check(0, kind, "gamma", "selftest failed");
    /* overlay: premultiplied 50 % red over white in the left half, nothing on the right */
    for (int i = 0; i < W * H; i++) pic[i] = 0xFFFFFFFFu;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) layer[y * W + x] = x < W / 2 ? 0x80800000u : 0u;
    if (pvr_d3d11_selftest(warp, W, H, pic, W, H, 4.f / 3.f, GAMMA_DEFAULT, layer, out, dev, sizeof dev)) {
        bad = 0;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)   /* 0x80 + 0xFF * (1 - 0x80/0xFF) = 0xFF; G, B: 0xFF * 0x7F/0xFF = 0x7F */
                bad += !near_px(out[y * W + x], x < W / 2 ? 0xFFFF7F7Fu : 0xFFFFFFFFu, 1);
        snprintf(d, sizeof d, "%d pixels wrong (left 0x%08X, right 0x%08X)", bad, (unsigned)out[0], (unsigned)out[W - 1]);
        check(bad == 0, kind, "overlay layer blended over the picture", bad ? d : "");
    } else check(0, kind, "overlay", "selftest failed");
done:
    free(pic);
    free(out);
    free(layer);
    return any;
}

/* the presenter links overlay_layer (overlay.cpp) and the display gamma */
int main(void) {
    int hw = run(0);
    int warp = run(1);
    if (!warp) { g_fail++; printf("FAIL WARP: no device (WARP ships with Windows)\n"); }
    printf("test_d3d11: %d passed, %d failed%s\n", g_pass, g_fail, hw ? "" : " (no hardware device: WARP only)");
    return g_fail ? 1 : 0;
}
