/* Illbleed's widescreen, guest side (pvr.h "Widescreen"; game_illbleed.c
 * hooks it in): Ninja's horizontal projection factor and the stage draw
 * loop's own view-angle cull.  Moved from pvr_display.c unchanged (docs/
 * RUNTIME_SPLIT.md); D2's counterpart is d2_wide.c. */
#include "sh4.h"
#include "pvr.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Ninja's horizontal projection factor _nj_scr_aspect_x_ (the game sets 1.0
 * through njSetAspect(1.0, 0.9) at start-up) divided by the widescreen
 * factor, so 3D is projected (and frustum-culled) `wide` times as wide into
 * the same columns.  Applied at every vblank whenever the value is not the
 * one written here (the game set it again); nothing is written at 4:3. */
#define NJ_SCR_ASPECT_X 0x8C1C8A98u
#define NJ_SCREEN       0x8C1C8A64u   /* NJS_SCREEN: dist, w, h, cx, cy */
static int known;      /* in save states (pvr_display_state_io, ill_wide_state_*) */
static float written, applied, orig;   /* applied: the factor `written` used; orig: the game's value */
void ill_wide_vblank(sh4_ctx *c) {
    float wide = pvr_wide_factor();
    if (!c || !c->ram) return;
    if (known && applied > 0.f && wide != applied) {   /* changed live (overlay menu): the game's value back */
        float v;
        memcpy(&v, c->ram + SH4_RAM_OFF(NJ_SCR_ASPECT_X), 4);
        if (v == written) { v = orig != 0.f ? orig : v * applied; memcpy(c->ram + SH4_RAM_OFF(NJ_SCR_ASPECT_X), &v, 4); }
        known = 0;
    }
    if (!(wide > 1.f)) return;
    float v;
    memcpy(&v, c->ram + SH4_RAM_OFF(NJ_SCR_ASPECT_X), 4);
    if (known && v == written) return;
    float nv = v / wide;
    memcpy(c->ram + SH4_RAM_OFF(NJ_SCR_ASPECT_X), &nv, 4);
    known = 1;
    written = nv;
    applied = wide;
    orig = v;
    if (v != 0.f) {
        float scr[5];
        memcpy(scr, c->ram + SH4_RAM_OFF(NJ_SCREEN), sizeof scr);
        fprintf(stderr, "[pvr] widescreen x%.4f: _nj_scr_aspect_x_ %.4f -> %.4f (screen dist %.1f, %gx%g, centre %g,%g)\n",
                wide, v, nv, scr[0], scr[1], scr[2], scr[3], scr[4]);
    }
}

/* The game's own view-angle cull (a second one besides Ninja's frustum):
 * the stage-part draw loop FUN_8C07FFFC takes in R6 the half view angle in
 * Ninja units (0x1999 = 36 deg at all eight call sites; a 4:3 view is
 * +-38.7 deg) and skips a part whose bounding circle lies outside
 * camera yaw +-R6, so at 16:9 (+-46.8 deg) whole wall and furniture parts
 * near the screen edges popped in late.  Widened the Hor+ way:
 * R6' = atan(tan(R6) * wide), the same margin inside the wider view.  Entry
 * hook (config/hooks.txt); nothing changes at 4:3. */
#define STAGE_DRAW_LOOP 0x8C07FFFCu
static uint32_t ill_wide_angle(uint32_t a, float wide) {
    static uint32_t last_a, last_r;
    static float last_w;
    if (a == last_a && wide == last_w) return last_r;
    const double k = 6.283185307179586 / 65536.0;
    double r = atan(tan((double)a * k) * (double)wide) / k;
    last_a = a;
    last_w = wide;
    last_r = (uint32_t)(r + 0.5);
    return last_r;
}
int ill_wide_hook(sh4_ctx *c, uint32_t addr) {
    if (addr != STAGE_DRAW_LOOP) return 0;
    float wide = pvr_wide_factor();
    uint32_t a = c->r[6];
    if (wide > 1.f && a > 0 && a < 0x3800u) {   /* a half angle below ~79 deg */
        uint32_t w = ill_wide_angle(a, wide);
        if (w > 0x3800u) w = 0x3800u;
        static int logged;
        if (!logged) {
            logged = 1;
            fprintf(stderr, "[pvr] widescreen x%.4f: stage view-angle cull +-%.1f -> +-%.1f deg\n", wide,
                    a * 360.0 / 65536.0, w * 360.0 / 65536.0);
        }
        c->r[6] = w;
    }
    return 1;
}

/* ---- save states: the patch is in guest RAM.  A state saved at another
 * widescreen factor gets the game's own value back, and this run's factor
 * is applied at the next vblank (pvr_display_state_io writes the fields) */
void ill_wide_state_get(float *applied_out, int32_t *known_out, float *written_out) {
    (void)applied_out;   /* the running factor, as pvr_display_state_io set it */
    *known_out = known;
    *written_out = written;
}
void ill_wide_state_loaded(sh4_ctx *c, float wide, int32_t known_in, float written_in) {
    known = known_in;
    written = written_in;
    if (known && wide != pvr_wide_factor() && c && c->ram) {
        float v;
        memcpy(&v, c->ram + SH4_RAM_OFF(NJ_SCR_ASPECT_X), 4);
        if (v == written) {
            v *= wide;
            memcpy(c->ram + SH4_RAM_OFF(NJ_SCR_ASPECT_X), &v, 4);
        }
        known = 0;
        fprintf(stderr, "[savestate] state saved at widescreen x%.4f, running at x%.4f\n", wide, pvr_wide_factor());
    }
}
