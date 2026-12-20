/* Renderer and presenter selection, and the Vulkan crash guard: see
 * rendersel.h.  The decisions are pure (test_rendersel); the marker file
 * functions are the only I/O. */
#include "rendersel.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

const char *const rsel_renderer_names[3] = {"auto", "vulkan", "software"};

static int rsel_ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

int rsel_parse_renderer(const char *v, int *out) {
    if (!v) return 0;
    if (rsel_ieq(v, "auto") || !strcmp(v, "0")) *out = RENDERER_AUTO;
    else if (rsel_ieq(v, "vulkan") || rsel_ieq(v, "vk") || rsel_ieq(v, "gpu") || !strcmp(v, "1")) *out = RENDERER_VULKAN;
    else if (rsel_ieq(v, "software") || rsel_ieq(v, "soft") || !strcmp(v, "2")) *out = RENDERER_SOFTWARE;
    else return 0;
    return 1;
}

int rsel_parse_present(const char *v) {
    if (!v || !*v) return PRESENT_AUTO;
    if (rsel_ieq(v, "vulkan") || rsel_ieq(v, "vk")) return PRESENT_VULKAN;
    if (rsel_ieq(v, "d3d11") || rsel_ieq(v, "d3d") || rsel_ieq(v, "dx11")) return PRESENT_D3D11;
    if (rsel_ieq(v, "gdi")) return PRESENT_GDI;
    return PRESENT_AUTO;
}

rsel_decision rsel_decide(int option, int present, int crashed, int marker) {
    rsel_decision d;
    memset(&d, 0, sizeof d);
    d.renderer_after = option;
    if (option == RENDERER_SOFTWARE) { d.why = RSEL_SOFT_CHOSEN; return d; }
    if (present == PRESENT_D3D11 || present == PRESENT_GDI) { d.why = RSEL_SOFT_PRESENT; return d; }
    if (marker) {   /* the last Vulkan start died: software once, and remembered */
        d.why = RSEL_SOFT_CRASH_NOW;
        d.record_crash = 1;
        d.renderer_after = RENDERER_AUTO;
        return d;
    }
    if (option == RENDERER_AUTO && crashed) { d.why = RSEL_SOFT_CRASHED_BEFORE; return d; }
    d.try_vulkan = 1;
    d.why = RSEL_VULKAN;
    return d;
}

int rsel_presenters(int present, int vulkan_renderer, int out[3]) {
    int n = 0;
    if (vulkan_renderer && (present == PRESENT_AUTO || present == PRESENT_VULKAN)) out[n++] = PRESENT_VULKAN;
    if (present != PRESENT_GDI) out[n++] = PRESENT_D3D11;
    out[n++] = PRESENT_GDI;
    return n;
}

const char *rsel_present_name(int p) {
    switch (p) {
    case PRESENT_VULKAN: return "the Vulkan swapchain";
    case PRESENT_D3D11: return "Direct3D 11";
    case PRESENT_GDI: return "GDI";
    default: return "?";
    }
}

const char *rsel_why_text(int why) {
    switch (why) {
    case RSEL_VULKAN: return "Vulkan";
    case RSEL_SOFT_CHOSEN: return "software renderer chosen (Settings or ILLBLEED_RENDERER)";
    case RSEL_SOFT_PRESENT: return "software renderer: ILLBLEED_PRESENT asks for a presenter of the native picture";
    case RSEL_SOFT_CRASH_NOW: return "software renderer: the last start closed while Vulkan was starting (a crash or a hang)";
    case RSEL_SOFT_CRASHED_BEFORE: return "software renderer: Vulkan crashed at an earlier start";
    case RSEL_SOFT_NO_DEVICE: return "software renderer: no usable Vulkan 1.3 device";
    case RSEL_SOFT_NO_SWAPCHAIN: return "software renderer: Vulkan cannot show a picture in this window";
    default: return "?";
    }
}

const char *rsel_toast(int why) {
    switch (why) {
    case RSEL_SOFT_CRASH_NOW:
        return "STILLBLEED closed while starting Vulkan last time: using the software renderer at 640x480. "
               "To try Vulkan again: Settings > Display > Renderer (advanced options)";
    case RSEL_SOFT_CRASHED_BEFORE:
        return "Software renderer at 640x480: Vulkan crashed at an earlier start. "
               "To try it again: Settings > Display > Renderer (advanced options)";
    case RSEL_SOFT_NO_DEVICE:
        return "Vulkan is not available on this PC: using the software renderer at 640x480 (see README)";
    case RSEL_SOFT_NO_SWAPCHAIN:
        return "Vulkan cannot show a picture here: using the software renderer at 640x480 (see README)";
    default: return NULL;
    }
}

/* 120 presented vblanks (2 s) and 30 good renders, or 600 presented vblanks
 * (10 s, e.g. waiting on the start screen, where nothing is rendered) */
int rsel_marker_done(unsigned long renders, unsigned long presents, int windowed) {
    if (!windowed) return renders >= 30;
    return (renders >= 30 && presents >= 120) || presents >= 600;
}

void rsel_marker_path(const char *ini, char *out, unsigned cap) {
    if (!cap) return;
    if (!ini || !*ini) { out[0] = 0; return; }
    snprintf(out, cap, "%s.vulkan-starting", ini);
}

#ifdef _WIN32
int rsel_marker_exists(const char *path) {
    return path && *path && GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}
int rsel_marker_write(const char *path) {
    if (!path || !*path) return 0;
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    static const char text[] = "Vulkan is starting. If this file is here when the game starts, the last start\r\n"
                               "closed (crashed or was ended) before Vulkan ran: the game then uses the software renderer.\r\n";
    DWORD n = 0;
    WriteFile(h, text, (DWORD)(sizeof text - 1), &n, NULL);
    CloseHandle(h);
    return 1;
}
static DWORD WINAPI rsel_remove_thread(LPVOID p) {
    DeleteFileA((const char *)p);
    free(p);
    return 0;
}
void rsel_marker_remove(const char *path, int async) {
    if (!path || !*path) return;
    if (async) {
        size_t n = strlen(path) + 1;
        char *c = (char *)malloc(n);
        if (c) {
            memcpy(c, path, n);
            HANDLE t = CreateThread(NULL, 0, rsel_remove_thread, c, 0, NULL);
            if (t) { CloseHandle(t); return; }
            free(c);
        }
    }
    DeleteFileA(path);
}
#else
int rsel_marker_exists(const char *path) { (void)path; return 0; }
int rsel_marker_write(const char *path) { (void)path; return 0; }
void rsel_marker_remove(const char *path, int async) { (void)path; (void)async; }
#endif
