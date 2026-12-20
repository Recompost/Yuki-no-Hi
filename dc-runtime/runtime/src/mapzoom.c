/* Zoom for the game's in-game map (mapzoom.h). */
#include "mapzoom.h"
#include "hostopt.h"
#include "kbm.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int mapzoom_is_map(uint32_t lock, uint32_t screen) {
    return lock == 3 && (screen == MZ_SCREEN_MAP || screen == MZ_SCREEN_MENU_MAP);
}

uint32_t mapzoom_literal(float zoom) {
    if (zoom == 1.f) return MZ_SCALE_GAME;
    float s = 0.6f * zoom;
    uint32_t u;
    memcpy(&u, &s, 4);
    return u;
}

static float clampz(float z) { return z < MAPZOOM_MIN ? MAPZOOM_MIN : z > MAPZOOM_MAX ? MAPZOOM_MAX : z; }

int mapzoom_step(mapzoom *m, int map, uint8_t *lt, uint8_t *rt, unsigned dt, float wheel) {
    if (dt < 1) dt = 1;
    if (dt > 4) dt = 4;
    const int l = *lt >= (m->l_eat ? MZ_TRIG_OFF : MZ_TRIG_ON);
    const int r = *rt >= (m->r_eat ? MZ_TRIG_OFF : MZ_TRIG_ON);
    if (!l) m->l_eat = 0;
    if (!r) m->r_eat = 0;
    if (!l && !r) m->latch = 0;
    const float before = m->zoom;
    if (map) {
        if (l) m->l_eat = 1;   /* the game ignores L / R on the map: the press is the zoom's */
        if (r) m->r_eat = 1;
        if (l && r) {          /* both: the game's own scale */
            if (!m->latch) m->zoom = 1.f;
            m->latch = 1;
        } else if (!m->latch && (l || r)) {
            const float amount = ((r ? (float)*rt : 0.f) - (l ? (float)*lt : 0.f)) / 255.f;
            m->zoom = clampz(m->zoom * powf(2.f, amount * (float)dt / MZ_DOUBLE_VB));
            /* a detent at the game's scale: passing it stops there until let go */
            if ((before < 1.f && m->zoom > 1.f) || (before > 1.f && m->zoom < 1.f)) {
                m->zoom = 1.f;
                m->latch = 1;
            }
        }
        if (wheel != 0.f && !(l || r)) {
            const float b = m->zoom;
            float z = clampz(b * powf(MZ_WHEEL_STEP, wheel));
            if ((b < 1.f && z > 1.f) || (b > 1.f && z < 1.f) || fabsf(z - 1.f) < 1e-3f) z = 1.f;
            m->zoom = z;
        }
    }
    if (m->l_eat) *lt = 0;   /* held until let go, also if the map closes meanwhile */
    if (m->r_eat) *rt = 0;
    return m->zoom != before;
}

int mappan_pad_dir(uint32_t pressed, uint8_t jx, uint8_t jy) {
    return (pressed & MP_DIR_BITS) || abs((int)jx - 128) >= MP_STICK_DEAD || abs((int)jy - 128) >= MP_STICK_DEAD;
}

int mappan_map_live(float fade) { return (int)(fade * 255.f) >= 255; }

int mappan_step(float *sx, float *sy, float dx, float dy, int sens, int pad_dir) {
    if (pad_dir || (dx == 0.f && dy == 0.f)) return 0;   /* the pad wins; the counts are dropped */
    const float k = (float)sens * MP_PX_PER_SENS;
    *sx -= dx * k;   /* the stick's direction: right / down subtract */
    *sy -= dy * k;
    return 1;
}

/* ---- guest side ---- */
static mapzoom g_mz = {1.f, 0, 0, 0};
static uint64_t g_last_vb;
static int g_moving, g_loaded;

static uint32_t mz_rd32(const uint8_t *ram, uint32_t a) {
    uint32_t v;
    memcpy(&v, ram + SH4_RAM_OFF(a), 4);
    return v;
}

float mapzoom_current(void) { return g_mz.zoom; }

void mapzoom_state_loaded(void) {
    g_mz.latch = 0;
    g_moving = 0;
    g_loaded = 1;   /* the next poll takes a zoomed state's zoom (see mapzoom.h) */
}

void mapzoom_poll(sh4_ctx *c, uint8_t *lt, uint8_t *rt, uint64_t vblank) {
    float wheel = kbm_wheel_take();   /* taken in any case: notches turned in play do not wait for the map */
    if (!c || !c->ram || hostopt_capture_game()) return;   /* Settings open: the game sees an idle pad anyway */
    const int on = g_hostopt.map_zoom != 0;
    const int map = mapzoom_is_map(mz_rd32(c->ram, MZ_EVENT_LOCK), mz_rd32(c->ram, MZ_SCREEN));
    const uint32_t lit = mz_rd32(c->ram, MZ_SCALE_LIT);
    if (g_loaded) {
        g_loaded = 0;
        float s;
        memcpy(&s, &lit, 4);
        if (on && map && lit != MZ_SCALE_GAME && s >= 0.6f * MAPZOOM_MIN && s <= 0.6f * MAPZOOM_MAX) {
            g_mz.zoom = s / 0.6f;
            fprintf(stderr, "[mapzoom] state load: zoom %.3f\n", g_mz.zoom);
        }
    }
    if (on) {
        uint64_t dt = vblank > g_last_vb ? vblank - g_last_vb : 1;
        g_last_vb = vblank;
        if (mapzoom_step(&g_mz, map, lt, rt, (unsigned)(dt > 4 ? 1 : dt), map ? wheel : 0.f)) g_moving = 1;
        else if (g_moving && !g_mz.l_eat && !g_mz.r_eat) {
            g_moving = 0;
            fprintf(stderr, "[mapzoom] vblank %llu: zoom %.3f\n", (unsigned long long)vblank, g_mz.zoom);
        }
    } else {
        g_mz.l_eat = g_mz.r_eat = g_mz.latch = 0;
    }
    const uint32_t want = on && map ? mapzoom_literal(g_mz.zoom) : MZ_SCALE_GAME;
    if (lit != want) memcpy(c->ram + SH4_RAM_OFF(MZ_SCALE_LIT), &want, 4);
}

static float mz_rdf(const uint8_t *ram, uint32_t a) {
    float f;
    memcpy(&f, ram + SH4_RAM_OFF(a), 4);
    return f;
}
static void mz_wrf(uint8_t *ram, uint32_t a, float f) { memcpy(ram + SH4_RAM_OFF(a), &f, 4); }

void mappan_poll(sh4_ctx *c, uint32_t pressed, uint8_t jx, uint8_t jy, uint64_t vblank) {
    static int panning, back_prev;
    float dx, dy;
    kbm_map_pan_take(&dx, &dy);   /* taken in any case: nothing saved up */
    const int back = kbm_back_click();
    const int back_press = back && !back_prev;
    back_prev = back;
    if (!c || !c->ram || hostopt_capture_game()) return;
    if (!mapzoom_is_map(mz_rd32(c->ram, MZ_EVENT_LOCK), mz_rd32(c->ram, MZ_SCREEN))) {
        panning = 0;
        return;
    }
    float sx = mz_rdf(c->ram, MP_SCROLL_X), sy = mz_rdf(c->ram, MP_SCROLL_Y);
    int16_t recentre;
    memcpy(&recentre, c->ram + SH4_RAM_OFF(MP_RECENTRE), 2);
    /* the game scrolls and clamps only while the map is fully faded in (as
     * the map opens the fade is 1 for ~30 vblanks more, the world fading
     * out: what is written then the map's set-up zeroes) */
    if (!mappan_map_live(mz_rdf(c->ram, MP_FADE))) return;
    if (back_press) {   /* the right button closes at once (mapzoom.h) */
        if (sx != 0.f || sy != 0.f || recentre) {
            const int16_t z = 0;
            mz_wrf(c->ram, MP_SCROLL_X, 0.f);
            mz_wrf(c->ram, MP_SCROLL_Y, 0.f);
            memcpy(c->ram + SH4_RAM_OFF(MP_RECENTRE), &z, 2);
        }
        fprintf(stderr, "[mappan] vblank %llu: right button: back (scroll %.1f %.1f set to 0)\n",
                (unsigned long long)vblank, sx, sy);
        panning = 0;
        return;
    }
    if (recentre) return;   /* the game's re-centre runs to its end */
    if (mappan_step(&sx, &sy, dx, dy, g_hostopt.mouse_sens, mappan_pad_dir(pressed, jx, jy))) {
        mz_wrf(c->ram, MP_SCROLL_X, sx);   /* the game clamps it to the map in its frame */
        mz_wrf(c->ram, MP_SCROLL_Y, sy);
        panning = 1;
    } else if (panning && dx == 0.f && dy == 0.f) {
        panning = 0;
        fprintf(stderr, "[mappan] vblank %llu: scroll %.1f %.1f\n", (unsigned long long)vblank, sx, sy);
    }
}
