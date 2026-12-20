/* The map zoom (mapzoom.h): L / R and the wheel change the zoom only on the
 * map, with the detent at 1x, both triggers back to 1x and the range
 * 0.25..4; the triggers are kept from the game on the map and until let go;
 * the guest side writes the map's scale literal while the map is up, puts
 * 0.6 back off the map, takes a zoomed state's zoom, and with the option off
 * changes neither the pad nor guest memory.  The mouse pan (mappan_*): the
 * stick's direction at sens / 80 px a count, the pad's directions win, only
 * once the map has faded in. */
#include "mapzoom.h"
#include "hostopt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail, g_pass;

#define CHECK(cond) do { \
    if (cond) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)
#define CHECK_EQ(a, b) do { \
    long long a_ = (long long)(a), b_ = (long long)(b); \
    if (a_ == b_) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s == %lld, expected %lld\n", __FILE__, __LINE__, #a, a_, b_); } \
} while (0)
#define CHECK_NEAR(a, b, tol) do { \
    double a_ = (double)(a), b_ = (double)(b); \
    if (fabs(a_ - b_) <= (tol)) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s == %g, expected %g\n", __FILE__, __LINE__, #a, a_, b_); } \
} while (0)

/* n readings of the triggers (one vblank each); returns the last pad given to the game */
static void hold(mapzoom *m, int map, uint8_t lt, uint8_t rt, int n, uint8_t *glt, uint8_t *grt) {
    for (int i = 0; i < n; i++) {
        uint8_t l = lt, r = rt;
        mapzoom_step(m, map, &l, &r, 1, 0.f);
        if (glt) *glt = l;
        if (grt) *grt = r;
    }
}

static void triggers(void) {
    mapzoom m = {1.f, 0, 0, 0};
    uint8_t l, r;
    hold(&m, 1, 0, 255, 45, &l, &r);   /* R: in, doubling in 45 vblanks */
    CHECK_NEAR(m.zoom, 2.0, 0.01);
    CHECK_EQ(r, 0);                     /* kept from the game */
    hold(&m, 1, 0, 255, 200, NULL, NULL);
    CHECK_NEAR(m.zoom, MAPZOOM_MAX, 1e-6);
    hold(&m, 1, 0, 0, 1, &l, &r);       /* let go */
    CHECK_EQ(m.r_eat, 0);
    hold(&m, 1, 255, 0, 200, &l, NULL); /* L: out, stops at 1x */
    CHECK_NEAR(m.zoom, 1.0, 0);
    CHECK_EQ(l, 0);
    hold(&m, 1, 0, 0, 1, NULL, NULL);
    hold(&m, 1, 255, 0, 45, NULL, NULL);
    CHECK_NEAR(m.zoom, 0.5, 0.01);
    hold(&m, 1, 255, 0, 200, NULL, NULL);
    CHECK_NEAR(m.zoom, MAPZOOM_MIN, 1e-6);
    hold(&m, 1, 0, 0, 1, NULL, NULL);
    hold(&m, 1, 0, 128, 45, NULL, NULL);   /* half a trigger: half the speed */
    CHECK_NEAR(m.zoom, 0.25 * pow(2.0, 128.0 / 255.0), 0.01);
    /* both: back to 1x at once, then nothing until both are let go */
    hold(&m, 1, 255, 255, 1, &l, &r);
    CHECK_NEAR(m.zoom, 1.0, 0);
    CHECK_EQ(l, 0);
    CHECK_EQ(r, 0);
    hold(&m, 1, 0, 255, 30, NULL, NULL);   /* L let go, R still held: latched */
    CHECK_NEAR(m.zoom, 1.0, 0);
    hold(&m, 1, 0, 0, 1, NULL, NULL);
    hold(&m, 1, 0, 255, 10, NULL, NULL);
    CHECK(m.zoom > 1.f);
    /* a trigger below the press threshold is the game's, nothing changes */
    hold(&m, 1, 0, 0, 1, NULL, NULL);
    float z = m.zoom;
    hold(&m, 1, 40, 0, 10, &l, NULL);
    CHECK_EQ(l, 40);
    CHECK_NEAR(m.zoom, z, 0);
}

static void outside_the_map(void) {
    mapzoom m = {1.5f, 0, 0, 0};
    uint8_t l, r;
    hold(&m, 0, 255, 255, 10, &l, &r);   /* in play: L / R are the game's, the zoom stays */
    CHECK_EQ(l, 255);
    CHECK_EQ(r, 255);
    CHECK_NEAR(m.zoom, 1.5, 0);
    uint8_t a = 0, b = 0;
    CHECK_EQ(mapzoom_step(&m, 0, &a, &b, 1, 3.f), 0);   /* the wheel too */
    CHECK_NEAR(m.zoom, 1.5, 0);
    /* held as the map closes: kept from the game until let go */
    hold(&m, 0, 0, 0, 1, NULL, NULL);
    hold(&m, 1, 255, 0, 5, &l, NULL);
    hold(&m, 0, 255, 0, 5, &l, NULL);
    CHECK_EQ(l, 0);
    hold(&m, 0, 10, 0, 1, &l, NULL);     /* below the release threshold: let go */
    hold(&m, 0, 255, 0, 1, &l, NULL);    /* a new press in play is the game's (camera re-centre) */
    CHECK_EQ(l, 255);
}

static void wheel(void) {
    mapzoom m = {1.f, 0, 0, 0};
    uint8_t a = 0, b = 0;
    CHECK_EQ(mapzoom_step(&m, 1, &a, &b, 1, 1.f), 1);
    CHECK_NEAR(m.zoom, MZ_WHEEL_STEP, 1e-5);
    mapzoom_step(&m, 1, &a, &b, 1, 2.f);
    CHECK_NEAR(m.zoom, 2.0, 1e-4);
    mapzoom_step(&m, 1, &a, &b, 1, -4.f);   /* past 1x: stops there */
    CHECK_NEAR(m.zoom, 1.0, 0);
    mapzoom_step(&m, 1, &a, &b, 1, -1.f);
    mapzoom_step(&m, 1, &a, &b, 1, 1.f);    /* and back exactly */
    CHECK_NEAR(m.zoom, 1.0, 0);
    mapzoom_step(&m, 1, &a, &b, 1, -20.f);
    CHECK_NEAR(m.zoom, MAPZOOM_MIN, 1e-6);
    mapzoom_step(&m, 1, &a, &b, 1, 40.f);   /* a turn past 1x stops there too */
    CHECK_NEAR(m.zoom, 1.0, 0);
    mapzoom_step(&m, 1, &a, &b, 1, 40.f);
    CHECK_NEAR(m.zoom, MAPZOOM_MAX, 1e-6);
}

static void literal(void) {
    CHECK_EQ(mapzoom_literal(1.f), MZ_SCALE_GAME);
    float s;
    uint32_t u = mapzoom_literal(2.f);
    memcpy(&s, &u, 4);
    CHECK_NEAR(s, 1.2, 1e-6);
    CHECK(mapzoom_is_map(3, 6));
    CHECK(mapzoom_is_map(3, 5));
    CHECK(!mapzoom_is_map(3, 4));
    CHECK(!mapzoom_is_map(3, 12));
    CHECK(!mapzoom_is_map(0, 6));
    CHECK(!mapzoom_is_map(1, 6));
}

/* ---- the guest side on a RAM of its own ---- */
static uint8_t *g_ram;
static uint32_t rd(uint32_t a) { uint32_t v; memcpy(&v, g_ram + SH4_RAM_OFF(a), 4); return v; }
static void wr(uint32_t a, uint32_t v) { memcpy(g_ram + SH4_RAM_OFF(a), &v, 4); }
static float lit(void) { uint32_t u = rd(MZ_SCALE_LIT); float f; memcpy(&f, &u, 4); return f; }

static void guest(void) {
    g_ram = (uint8_t *)calloc(16u << 20, 1);
    if (!g_ram) { g_fail++; return; }
    sh4_ctx c;
    memset(&c, 0, sizeof c);
    c.ram = g_ram;
    wr(MZ_SCALE_LIT, MZ_SCALE_GAME);
    wr(MZ_EVENT_LOCK, 3);
    wr(MZ_SCREEN, 6);
    uint64_t vb = 1000;
    uint8_t l, r;
    /* off: the pad unchanged, nothing written */
    g_hostopt.map_zoom = 0;
    uint8_t *copy = (uint8_t *)malloc(16u << 20);
    if (!copy) { g_fail++; free(g_ram); return; }
    memcpy(copy, g_ram, 16u << 20);
    for (int i = 0; i < 60; i++) {
        l = 0; r = 255;
        mapzoom_poll(&c, &l, &r, vb++);
        CHECK(r == 255 && l == 0);
    }
    CHECK(memcmp(copy, g_ram, 16u << 20) == 0);
    CHECK_NEAR(mapzoom_current(), 1.0, 0);
    free(copy);
    /* on: R on the map zooms in through the literal */
    g_hostopt.map_zoom = 1;
    for (int i = 0; i < 45; i++) {
        l = 0; r = 255;
        mapzoom_poll(&c, &l, &r, vb++);
        CHECK_EQ(r, 0);
    }
    CHECK_NEAR(mapzoom_current(), 2.0, 0.01);
    CHECK_NEAR(lit(), 0.6 * mapzoom_current(), 1e-6);
    l = r = 0;
    mapzoom_poll(&c, &l, &r, vb++);
    /* Settings open: nothing changes */
    g_hostopt_capture = 1;
    l = 255; r = 0;
    mapzoom_poll(&c, &l, &r, vb++);
    CHECK_EQ(l, 255);
    CHECK_NEAR(lit(), 0.6 * mapzoom_current(), 1e-6);
    g_hostopt_capture = 0;
    /* the map from VISITOR STATUS: the same */
    wr(MZ_SCREEN, 5);
    l = r = 0;
    mapzoom_poll(&c, &l, &r, vb++);
    CHECK_NEAR(lit(), 0.6 * mapzoom_current(), 1e-6);
    /* the screen changes (the fade-out is over): 0.6 again, the zoom kept */
    wr(MZ_SCREEN, 4);
    mapzoom_poll(&c, &l, &r, vb++);
    CHECK_EQ(rd(MZ_SCALE_LIT), MZ_SCALE_GAME);
    wr(MZ_EVENT_LOCK, 0);
    wr(MZ_SCREEN, 0);
    mapzoom_poll(&c, &l, &r, vb++);
    CHECK_EQ(rd(MZ_SCALE_LIT), MZ_SCALE_GAME);
    CHECK_NEAR(mapzoom_current(), 2.0, 0.01);
    /* reopened: zoomed again */
    wr(MZ_EVENT_LOCK, 3);
    wr(MZ_SCREEN, 6);
    mapzoom_poll(&c, &l, &r, vb++);
    CHECK_NEAR(lit(), 0.6 * mapzoom_current(), 1e-6);
    /* a state saved at 3x on the map: its zoom is taken */
    wr(MZ_SCALE_LIT, mapzoom_literal(3.f));
    mapzoom_state_loaded();
    mapzoom_poll(&c, &l, &r, vb++);
    CHECK_NEAR(mapzoom_current(), 3.0, 1e-5);
    CHECK_NEAR(lit(), 1.8, 1e-5);
    /* a state saved zoomed, loaded in play: 0.6 back */
    wr(MZ_EVENT_LOCK, 0);
    wr(MZ_SCREEN, 0);
    wr(MZ_SCALE_LIT, mapzoom_literal(2.f));
    mapzoom_state_loaded();
    mapzoom_poll(&c, &l, &r, vb++);
    CHECK_EQ(rd(MZ_SCALE_LIT), MZ_SCALE_GAME);
    /* ... or with the option off, even on the map */
    g_hostopt.map_zoom = 0;
    wr(MZ_EVENT_LOCK, 3);
    wr(MZ_SCREEN, 6);
    wr(MZ_SCALE_LIT, mapzoom_literal(2.f));
    mapzoom_state_loaded();
    l = 255; r = 255;
    mapzoom_poll(&c, &l, &r, vb++);
    CHECK_EQ(rd(MZ_SCALE_LIT), MZ_SCALE_GAME);
    CHECK(l == 255 && r == 255);
    /* no RAM: nothing touched */
    sh4_ctx none;
    memset(&none, 0, sizeof none);
    mapzoom_poll(&none, &l, &r, vb++);
    mapzoom_poll(NULL, &l, &r, vb++);
    free(g_ram);
}

/* the mouse pan: the stick's direction, sens / 80 pixels a count, the pad wins */
static void pan(void) {
    float sx = 10.f, sy = -4.f;
    CHECK(mappan_step(&sx, &sy, 20.f, 0.f, 40, 0));   /* right 20 counts at the default 40: view right 10 px */
    CHECK_NEAR(sx, 0.f, 1e-6);
    CHECK_NEAR(sy, -4.f, 1e-6);
    CHECK(mappan_step(&sx, &sy, 0.f, 8.f, 80, 0));    /* down 8 at 80: view down 8 px */
    CHECK_NEAR(sy, -12.f, 1e-6);
    CHECK(!mappan_step(&sx, &sy, 0.f, 0.f, 40, 0));   /* no movement: nothing */
    CHECK(!mappan_step(&sx, &sy, 50.f, 50.f, 40, 1)); /* a direction held on the pad: the pad's */
    CHECK_NEAR(sx, 0.f, 1e-6);
    CHECK_NEAR(sy, -12.f, 1e-6);
    /* the pad's directions: the D-pad bits, the stick past the game's dead zone */
    CHECK(!mappan_pad_dir(0, 128, 128));
    CHECK(!mappan_pad_dir(0x0E /* B A Start */, 147, 109));
    CHECK(mappan_pad_dir(0x10, 128, 128));
    CHECK(mappan_pad_dir(0x80, 128, 128));
    CHECK(mappan_pad_dir(0, 148, 128));
    CHECK(mappan_pad_dir(0, 128, 108));
    /* the map takes scroll input only faded in: alpha (int)(fade * 255) == 255 */
    CHECK(mappan_map_live(1.f));
    CHECK(!mappan_map_live(0.996f));
    CHECK(!mappan_map_live(0.314f));
    CHECK(!mappan_map_live(0.f));
    /* the guest side: no movement taken, the map's scroll untouched; off
     * the map nothing read or written */
    g_ram = (uint8_t *)calloc(16u << 20, 1);
    if (!g_ram) { g_fail++; return; }
    sh4_ctx c;
    memset(&c, 0, sizeof c);
    c.ram = g_ram;
    wr(MZ_EVENT_LOCK, 3);
    wr(MZ_SCREEN, 6);
    float one = 1.f;
    memcpy(g_ram + SH4_RAM_OFF(MP_FADE), &one, 4);
    float s = 37.5f;
    uint32_t u;
    memcpy(&u, &s, 4);
    wr(MP_SCROLL_X, u);
    mappan_poll(&c, 0, 128, 128, 1);
    CHECK_EQ(rd(MP_SCROLL_X), u);
    mappan_poll(NULL, 0, 128, 128, 2);
    free(g_ram);
}

static void preset(void) {
    CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "map_zoom"), 1);
    CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "map_zoom"), 0);
    g_hostopt.map_zoom = 0;
    g_hostopt.menu_heading_jump = 0;
    int base = hostopt_guest_modified();
    g_hostopt.map_zoom = 1;
    CHECK(hostopt_guest_modified());
    g_hostopt.map_zoom = 0;
    CHECK_EQ(hostopt_guest_modified(), base);
}

int main(void) {
    triggers();
    outside_the_map();
    wheel();
    literal();
    guest();
    pan();
    preset();
    printf("test_mapzoom: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
