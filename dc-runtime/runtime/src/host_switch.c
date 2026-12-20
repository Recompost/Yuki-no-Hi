/* host_switch.c -- the Switch's start-up (docs/PORTABILITY.md, step 5).
 *
 * The game's folder is sdmc:/stillbleed: data/files/1ST_READ.BIN,
 * data/disc_image.txt (or a .gdi in data) and saves/ are relative to it, as
 * beside the exe on Windows.  A homebrew program has no environment, so the
 * ILLBLEED_* options a Windows run takes from it are read from
 * sdmc:/stillbleed/env.txt: one NAME=value per line, # starts a comment. */
#ifdef __SWITCH__
#include <switch.h>

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "pvr_dk.h"

#define SWITCH_HOME "sdmc:/stillbleed"

void host_platform_init(void) {
    mkdir(SWITCH_HOME, 0777);
    chdir(SWITCH_HOME);
    FILE *f = fopen("env.txt", "r");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (!*s || *s == '#') continue;
        char *eq = strchr(s, '=');
        if (!eq || eq == s) continue;
        *eq = 0;
        setenv(s, eq + 1, 1);
    }
    fclose(f);
}

/* The picture on the screen (step 5, before deko3d): the scanned-out frame
 * (0xAARRGGBB, e.g. 640x480) scaled to 720 lines at 4:3, nearest pixel,
 * centred on a 1280x720 libnx framebuffer (RGBA8888), double-buffered.
 * framebufferEnd queues it for the next vsync.  The applet asking the program
 * to end (HOME > close, the emulator's window closed) ends it here. */
static Framebuffer g_fb;
static int g_fb_state;   /* 0 not made, 1 ready, -1 failed */
#define FB_W 1280
#define FB_H 720

/* Every vblank, with or without a picture: the applet's exit request, and
 * the memory the process uses (the budget, docs/PORTABILITY.md: a homebrew
 * started from the album gets about 440 MB, one started in place of a game
 * about 3 GB), logged at vblank 60 and every 600 vblanks (10 s), with the most so far. */
void switch_vblank(uint64_t vb) {
    if (!appletMainLoop()) {
        fprintf(stderr, "[switch] the applet asked the program to end\n");
        fflush(NULL);
        exit(0);
    }
    /* libnx takes all the memory there is as heap at start, so the kernel's
     * "used" figure is the whole budget; the allocator's own figures say what
     * the game uses: in use now, and the most its arena has grown to */
    static size_t peak;
    if (vb == 60 || vb % 600 == 0) {
        struct mallinfo mi = mallinfo();
        u64 total = 0;
        svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
        if ((size_t)mi.arena > peak) peak = (size_t)mi.arena;
        fprintf(stderr, "[switch] memory at vblank %llu: %zu MiB allocated, arena %zu MiB (most %zu MiB), budget %llu MiB;"
                " applet type %d\n",
                (unsigned long long)vb, (size_t)mi.uordblks >> 20, (size_t)mi.arena >> 20, peak >> 20,
                (unsigned long long)(total >> 20), (int)appletGetAppletType());
    }
}

void switch_present(const uint32_t *argb, int w, int h) {
    if (g_fb_state == 0 && pvr_dk_present(argb, w, h)) return;   /* pvr_dk.c: deko3d */
    if (g_fb_state == 0) {
        Result rc = framebufferCreate(&g_fb, nwindowGetDefault(), FB_W, FB_H, PIXEL_FORMAT_RGBA_8888, 2);
        if (R_SUCCEEDED(rc)) rc = framebufferMakeLinear(&g_fb);
        g_fb_state = R_SUCCEEDED(rc) ? 1 : -1;
        fprintf(stderr, "[switch] framebuffer %dx%d: %s (0x%X)\n", FB_W, FB_H, g_fb_state > 0 ? "ready" : "failed",
                (unsigned)rc);
    }
    if (g_fb_state < 0 || !argb || w <= 0 || h <= 0) return;
    u32 stride = 0;
    u32 *px = (u32 *)framebufferBegin(&g_fb, &stride);
    const int dw = FB_H * 4 / 3, x0 = (FB_W - dw) / 2;
    static int xmap[FB_W];
    static int xmap_w = -1;
    if (xmap_w != w) {
        for (int x = 0; x < dw; x++) xmap[x] = x * w / dw;
        xmap_w = w;
    }
    for (int y = 0; y < FB_H; y++) {
        u32 *row = (u32 *)((uint8_t *)px + (size_t)y * stride);
        const uint32_t *src = argb + (size_t)(y * h / FB_H) * (size_t)w;
        for (int x = 0; x < x0; x++) row[x] = 0xFF000000u;
        for (int x = 0; x < dw; x++) {
            uint32_t v = src[xmap[x]];   /* 0xAARRGGBB -> RGBA bytes (0xAABBGGRR) */
            row[x0 + x] = 0xFF000000u | (v & 0x0000FF00u) | (v >> 16 & 0xFFu) | (v & 0xFFu) << 16;
        }
        for (int x = x0 + dw; x < FB_W; x++) row[x] = 0xFF000000u;
    }
    framebufferEnd(&g_fb);
}
#endif
