/* D2 widescreen (d2_wide.c): D2's on-screen test 0x8C08F946 at 16:9.
 *
 * The test projects an object's centre (and two side points) through
 * njProjectScreen and calls it on screen when x is inside 0..640.  An object
 * in the right side area of a 16:9 picture (4:3 x 700: past the 4:3 edge,
 * inside the 16:9 one, which reaches 746.7) must pass: the three projections
 * keep the guest's x (here 0..640 spans the wide view), and the x the test
 * hands back (*r5) is widened at its exit like any mark.  Its frames-out-of-
 * view counter (object+0x50) stays 0 there, as at 4:3 with the object at the
 * equivalent position (0.2.0 counted it up).  njProjectScreen's
 * other callers (marks) still get x widened, and at 4:3 nothing changes.
 * The guest's side of each call is simulated with the hooks and RAM writes
 * the translated code makes. */
#include "../src/d2_wide.h"
#include "sh4.h"
#include "hostopt.h"
#include "pvr.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail, g_pass;
#define CHECK_NEAR(a, b) do { \
    double a_ = (a), b_ = (b); \
    if (fabs(a_ - b_) < 0.01) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s == %.3f, expected %.3f\n", __FILE__, __LINE__, #a, a_, b_); } \
} while (0)

#define NJ_SET_ASPECT     0x8C0A9CCCu
#define NJ_ASPECT_X       0x8C4B5CF4u
#define NJ_SCREEN         0x8C4B5CC0u
#define NJ_PROJECT_SCREEN 0x8C121260u
#define ON_SCREEN         0x8C08F946u
#define OBJ               0x8C6F0F20u
#define FRAME             0x8CFF0000u   /* the test's stack frame: out x, y at +0, +4; projection at +44 */

static float rdf(sh4_ctx *c, uint32_t a) { uint32_t u = sh4_read32(c, a); float f; memcpy(&f, &u, 4); return f; }
static void wrf(sh4_ctx *c, uint32_t a, float f) { uint32_t u; memcpy(&u, &f, 4); sh4_write32(c, a, u); }

/* njProjectScreen of a point at 4:3 screen x `x43`, as the guest computes it
 * with the projection it has (the factor divided in: about the centre),
 * returning to `ret`; the x it leaves at r6 after the exit hook */
static float project(sh4_ctx *c, float x43, uint32_t ret, uint32_t out) {
    float ax = rdf(c, NJ_ASPECT_X);   /* the game's 1.0 divided by the factor */
    wrf(c, out, 320.f + (x43 - 320.f) * ax);
    wrf(c, out + 4, 240.f);
    c->r[6] = out;
    c->pr = ret;
    d2_wide_hook_exit(c, NJ_PROJECT_SCREEN);
    return rdf(c, out);
}

/* one call of the on-screen test for an object at 4:3 screen x `x43`:
 * whether its 0..640 test passes, and the x handed back (*r5) */
static int on_screen(sh4_ctx *c, float x43, float *handed) {
    c->r[4] = OBJ;
    c->r[5] = FRAME;
    c->r[6] = FRAME + 4;
    d2_wide_hook(c, ON_SCREEN);
    float x = project(c, x43, 0x8C08FA2Cu, FRAME + 44);
    wrf(c, FRAME, x);                  /* the guest copies the centre out (*r5) */
    int seen = x > 0.f && x < 640.f;   /* its test (y is inside) */
    if (!seen) {                       /* the two side points */
        float s1 = project(c, x43 - 30.f, 0x8C08FAA8u, FRAME + 44);
        float s2 = project(c, x43 + 30.f, 0x8C08FAF8u, FRAME + 44);
        seen = (s1 > 0.f && s1 < 640.f) || (s2 > 0.f && s2 < 640.f);
    }
    /* object+0x50, the frames out of view (its callers act at > 60 / 90) */
    sh4_write32(c, OBJ + 0x50u, seen ? 0u : sh4_read32(c, OBJ + 0x50u) + 1u);
    d2_wide_hook_exit(c, ON_SCREEN);
    *handed = rdf(c, FRAME);
    return seen;
}

static void at_aspect(sh4_ctx *c, float wide) {
    pvr_set_wide_factor(wide);
    c->fr[4].f = 1.f;
    c->fr[5].f = 1.f;
    c->pr = 0x8C07AF5Au;               /* the display mode set */
    d2_wide_hook(c, NJ_SET_ASPECT);
    wrf(c, NJ_ASPECT_X, c->fr[4].f);   /* njSetAspect's store */
    wrf(c, NJ_SCREEN + 12, 320.f);     /* cx, cy */
    wrf(c, NJ_SCREEN + 16, 240.f);
}

int main(void) {
    sh4_ctx *c = calloc(1, sizeof *c);
    c->ram = calloc(1, 16u << 20);
    if (!c || !c->ram) return 2;
    g_hostopt.cutscene_zoom = 0;

    /* 16:9: an object in the right side area is on screen, its x handed back
     * where the player sees it (700); one in the 4:3 area likewise */
    at_aspect(c, 4.f / 3.f);
    float x;
    if (!on_screen(c, 700.f, &x)) { g_fail++; fprintf(stderr, "FAIL: 16:9, 4:3 x 700 (right side area) taken for off screen\n"); }
    else g_pass++;
    CHECK_NEAR(x, 700.f);
    if (!on_screen(c, 400.f, &x)) { g_fail++; fprintf(stderr, "FAIL: 16:9, 4:3 x 400 taken for off screen\n"); }
    else g_pass++;
    CHECK_NEAR(x, 400.f);
    /* past the 16:9 edge (746.7) it is off screen */
    if (on_screen(c, 760.f + 31.f, &x)) { g_fail++; fprintf(stderr, "FAIL: 16:9, 4:3 x 791 taken for on screen\n"); }
    else g_pass++;
    /* a mark (another njProjectScreen caller) is still widened */
    CHECK_NEAR(project(c, 700.f, 0x8C0F5736u, FRAME + 64), 700.f);

    /* 200 frames in the right side area: the frames-out-of-view counter stays
     * 0 (0.2.0 counted every frame, and its callers stop the object past 60) */
    for (int i = 0; i < 200; i++) on_screen(c, 700.f, &x);
    CHECK_NEAR(sh4_read32(c, OBJ + 0x50u), 0);

    /* 4:3: nothing changes; x 700 is off screen */
    at_aspect(c, 1.f);
    /* the same object at the equivalent 4:3 position (the guest's x, 605) */
    for (int i = 0; i < 200; i++) on_screen(c, 605.f, &x);
    CHECK_NEAR(sh4_read32(c, OBJ + 0x50u), 0);
    CHECK_NEAR(x, 605.f);
    /* past the 4:3 edge it counts up */
    for (int i = 0; i < 61; i++) on_screen(c, 731.f, &x);
    CHECK_NEAR(sh4_read32(c, OBJ + 0x50u), 61);
    if (on_screen(c, 700.f + 31.f, &x)) { g_fail++; fprintf(stderr, "FAIL: 4:3, x 731 taken for on screen\n"); }
    else g_pass++;
    on_screen(c, 400.f, &x);
    CHECK_NEAR(x, 400.f);

    printf("test_d2wide: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
