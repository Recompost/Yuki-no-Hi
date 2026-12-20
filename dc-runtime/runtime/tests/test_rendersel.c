/* Renderer / presenter selection and the Vulkan crash guard (rendersel.c):
 * the decisions, the option spellings, the presenter order, when the marker
 * goes, and the marker file itself (in the working directory). */
#include "rendersel.h"

#include <stdio.h>
#include <string.h>

static int g_fail, g_pass;
#define CHECK(c) do { if (c) g_pass++; else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static int order_is(int present, int vk, int a, int b, int c) {
    int o[3] = {-1, -1, -1};
    int n = rsel_presenters(present, vk, o);
    int want[3] = {a, b, c}, wn = (a >= 0) + (b >= 0) + (c >= 0);
    if (n != wn) return 0;
    for (int i = 0; i < n; i++)
        if (o[i] != want[i]) return 0;
    return 1;
}

int main(void) {
    int v = -1;
    /* option spellings */
    CHECK(rsel_parse_renderer("auto", &v) && v == RENDERER_AUTO);
    CHECK(rsel_parse_renderer("Vulkan", &v) && v == RENDERER_VULKAN);
    CHECK(rsel_parse_renderer("software", &v) && v == RENDERER_SOFTWARE);
    CHECK(rsel_parse_renderer("soft", &v) && v == RENDERER_SOFTWARE);   /* the old ILLBLEED_RENDERER=soft */
    CHECK(rsel_parse_renderer("2", &v) && v == RENDERER_SOFTWARE);
    CHECK(rsel_parse_renderer("gpu", &v) && v == RENDERER_VULKAN);   /* the old ILLBLEED_RENDERER=gpu */
    v = 7;
    CHECK(!rsel_parse_renderer("opengl", &v) && v == 7);
    CHECK(!rsel_parse_renderer(NULL, &v));
    CHECK(rsel_parse_present(NULL) == PRESENT_AUTO);
    CHECK(rsel_parse_present("") == PRESENT_AUTO);
    CHECK(rsel_parse_present("gdi") == PRESENT_GDI);
    CHECK(rsel_parse_present("D3D11") == PRESENT_D3D11);
    CHECK(rsel_parse_present("vulkan") == PRESENT_VULKAN);
    CHECK(rsel_parse_present("nonsense") == PRESENT_AUTO);
    CHECK(!strcmp(rsel_renderer_names[RENDERER_SOFTWARE], "software"));

    /* decisions */
    rsel_decision d = rsel_decide(RENDERER_AUTO, PRESENT_AUTO, 0, 0);
    CHECK(d.try_vulkan && d.why == RSEL_VULKAN && !d.record_crash && d.renderer_after == RENDERER_AUTO);
    d = rsel_decide(RENDERER_AUTO, PRESENT_AUTO, 0, 1);   /* marker present -> software, recorded */
    CHECK(!d.try_vulkan && d.why == RSEL_SOFT_CRASH_NOW && d.record_crash && d.renderer_after == RENDERER_AUTO);
    d = rsel_decide(RENDERER_VULKAN, PRESENT_AUTO, 0, 1);   /* an explicit Vulkan choice falls back too, kept as auto */
    CHECK(!d.try_vulkan && d.why == RSEL_SOFT_CRASH_NOW && d.record_crash && d.renderer_after == RENDERER_AUTO);
    d = rsel_decide(RENDERER_AUTO, PRESENT_AUTO, 1, 0);   /* crashed before: auto stays on software */
    CHECK(!d.try_vulkan && d.why == RSEL_SOFT_CRASHED_BEFORE && !d.record_crash);
    d = rsel_decide(RENDERER_VULKAN, PRESENT_AUTO, 1, 0); /* Vulkan chosen: tried again */
    CHECK(d.try_vulkan && d.why == RSEL_VULKAN);
    d = rsel_decide(RENDERER_SOFTWARE, PRESENT_AUTO, 0, 1);   /* software chosen: the marker is stale, nothing recorded */
    CHECK(!d.try_vulkan && d.why == RSEL_SOFT_CHOSEN && !d.record_crash && d.renderer_after == RENDERER_SOFTWARE);
    d = rsel_decide(RENDERER_AUTO, PRESENT_D3D11, 0, 0);  /* a native-picture presenter forces software */
    CHECK(!d.try_vulkan && d.why == RSEL_SOFT_PRESENT);
    d = rsel_decide(RENDERER_VULKAN, PRESENT_GDI, 0, 0);
    CHECK(!d.try_vulkan && d.why == RSEL_SOFT_PRESENT);
    d = rsel_decide(RENDERER_AUTO, PRESENT_VULKAN, 0, 0);
    CHECK(d.try_vulkan);

    /* presenter order */
    CHECK(order_is(PRESENT_AUTO, 1, PRESENT_VULKAN, PRESENT_D3D11, PRESENT_GDI));
    CHECK(order_is(PRESENT_AUTO, 0, PRESENT_D3D11, PRESENT_GDI, -1));
    CHECK(order_is(PRESENT_VULKAN, 0, PRESENT_D3D11, PRESENT_GDI, -1));   /* no Vulkan renderer: the next ones */
    CHECK(order_is(PRESENT_D3D11, 0, PRESENT_D3D11, PRESENT_GDI, -1));
    CHECK(order_is(PRESENT_GDI, 0, PRESENT_GDI, -1, -1));
    CHECK(order_is(PRESENT_GDI, 1, PRESENT_GDI, -1, -1));

    /* toasts: every fallback says why; a choice says nothing */
    CHECK(rsel_toast(RSEL_SOFT_NO_DEVICE) && strstr(rsel_toast(RSEL_SOFT_NO_DEVICE), "Vulkan is not available"));
    CHECK(rsel_toast(RSEL_SOFT_CRASH_NOW) && strstr(rsel_toast(RSEL_SOFT_CRASH_NOW), "Renderer"));
    CHECK(rsel_toast(RSEL_SOFT_CRASHED_BEFORE) && strstr(rsel_toast(RSEL_SOFT_CRASHED_BEFORE), "try it again"));
    CHECK(rsel_toast(RSEL_SOFT_NO_SWAPCHAIN) != NULL);
    CHECK(rsel_toast(RSEL_SOFT_CHOSEN) == NULL && rsel_toast(RSEL_VULKAN) == NULL && rsel_toast(RSEL_SOFT_PRESENT) == NULL);
    for (int w = 0; w < RSEL_COUNT; w++) CHECK(strcmp(rsel_why_text(w), "?") != 0);

    /* when the marker goes */
    CHECK(!rsel_marker_done(0, 0, 1));
    CHECK(!rsel_marker_done(29, 500, 1));
    CHECK(!rsel_marker_done(30, 119, 1));
    CHECK(rsel_marker_done(30, 120, 1));
    CHECK(rsel_marker_done(0, 600, 1));   /* the start screen: presented 10 s, nothing rendered */
    CHECK(!rsel_marker_done(29, 0, 0));
    CHECK(rsel_marker_done(30, 0, 0));    /* headless (ILLBLEED_VK_GUARD=1): renders only */

    /* the marker file */
    char p[256];
    rsel_marker_path("", p, sizeof p);
    CHECK(p[0] == 0);
    rsel_marker_path(NULL, p, sizeof p);
    CHECK(p[0] == 0);
    rsel_marker_path("test_rendersel.ini", p, sizeof p);
    CHECK(!strcmp(p, "test_rendersel.ini.vulkan-starting"));
#ifdef _WIN32
    rsel_marker_remove(p, 0);
    CHECK(!rsel_marker_exists(p));
    CHECK(rsel_marker_write(p));
    CHECK(rsel_marker_exists(p));
    rsel_marker_remove(p, 0);
    CHECK(!rsel_marker_exists(p));
    CHECK(!rsel_marker_exists(""));
#endif
    printf("test_rendersel: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
