/* D2 widescreen (d2_wide.h; the policy is pvr.h "Widescreen"; findings
 * skill d2.md "Widescreen"; docs/D2_CONTENT.md section 3).
 *
 * Projection.  D2's Ninja keeps `_nj_scr_aspect_x_` at 0x8C4B5CF4; every 3D
 * draw (and Ninja's frustum test) multiplies view x by it, and only
 * njSetAspect (0x8C0A9CCC) writes it: at start-up, when the display mode is
 * set (0x8C07AF6E / 0x8C07B03A, also around every movie), and in the
 * render-to-texture block 0x8C1390CA, which saves the value, sets its own for
 * the texture's render and puts the saved one back (calls returning to
 * 0x8C139242 and 0x8C139280).  An entry hook divides the game's x factor by
 * the widescreen factor, so 3D is projected (and culled) `wide` times as
 * wide into the 640 columns and the renderer stretches it back (Hor+).  The
 * restores pass back a value already divided and are left alone.  The
 * texture's own render is divided too: the renderer stretches every 3D
 * render by `wide` and keeps the native centre, so the texture comes out as
 * at 4:3.  A per-vblank patch of the variable (Illbleed's way) would divide
 * the restored value a second time.  When the factor changes (the aspect
 * setting, the window, the cutscene zoom) the value in RAM is rewritten at
 * the next frame, if it is still ours.
 *
 * Marks on 3D points.  njProjectScreen (0x8C121260) projects a 3D point to
 * screen x, y (to *r6) with the same factor, for 2D drawn over the 3D: the
 * fight's aiming sight and target marks, the item marks.  2D stays 4:3 in
 * the centre, so at the exit x is scaled about the screen centre by the
 * factor: the mark lands on the stretched 3D point, and the game's own
 * screen-space tests (is the target under the sight, on screen) see the
 * positions the player sees.
 *
 * D2's on-screen test (0x8C08F946).  It projects an object's centre and two
 * side points through njProjectScreen (returns 0x8C08FA2C, 0x8C08FAA8,
 * 0x8C08FAF8), counts the object on screen if one lands inside 0 < x < 640,
 * 0 < y < 480 (else object+0x50, a frames-out-of-view counter that callers
 * compare with 60 / 90, goes up) and hands the centre's screen x, y back to
 * its caller (*r5, *r6).  With x widened, the 640-column test is the 4:3
 * width and objects in the side areas count as off screen.  Those three
 * projections keep the guest's x (0..640 spans the whole wide view), and at
 * the function's exit the x handed back is widened like any mark.
 *
 * 2D layers.  The renderer's 1/w test (pvr_rlist.c strip_2d) finds 2D at
 * 1/w >= 0.05; Ninja's 2D functions draw at 1/w = 1/|priority| and D2 uses
 * priorities up to 3040 (the boot logos at 100: 1/w 0.01, which the test
 * calls 3D).  Entry hooks on njDrawPolygon2D, njDrawSprite2D (priority in
 * FR4) and njDrawTexture (the vertices' own z) record the 1/w values drawn;
 * an exact-flat strip at one of them, recorded within the last few vblanks,
 * is 2D (d2_wide_2d_layer).  A 3D strip would have to be exactly flat at
 * exactly that float to be taken for one.
 *
 * Cutscene zoom (hostopt cutscene_zoom, default on).  In-engine cutscenes are
 * drawn letterboxed (about 1.82:1).  While the game is in a scene (its mode
 * mask *(*0x8C2D1244) has 0x20 and no control bit: d2_game.c) the guest
 * keeps the 4:3 projection and the renderer zooms the 4:3 picture about the
 * centre so the picture between the bars fills the height (a sliver of each
 * side is cut at 16:9; on wider screens it stops at the bars' edges and the
 * sides stay black).  The zoom of a render is the one in effect when its
 * list was drawn. */
#include "d2_wide.h"
#include "sh4rt.h"
#include "game.h"
#include "hostopt.h"
#include "pvr.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NJ_SET_ASPECT      0x8C0A9CCCu
#define NJ_ASPECT_X        0x8C4B5CF4u
#define NJ_SCREEN          0x8C4B5CC0u   /* dist, w, h, cx, cy */
#define NJ_PROJECT_SCREEN  0x8C121260u
#define NJ_SET_CAMERA      0x8C126570u
#define NJ_DRAW_POLYGON_2D 0x8C0A8B3Cu
#define NJ_DRAW_TEXTURE    0x8C0A8C7Cu
#define NJ_DRAW_SPRITE_2D  0x8C0A8E28u
#define RTT_RESTORE_RET_1  0x8C139242u   /* njSetAspect(saved) in the render-to-texture block */
#define RTT_RESTORE_RET_2  0x8C139280u
#define D2_ON_SCREEN       0x8C08F946u   /* D2's on-screen test (object, out x r5, out y r6) */
#define ON_SCREEN_RET_1    0x8C08FA2Cu   /* its njProjectScreen calls: the centre (handed back) */
#define ON_SCREEN_RET_2    0x8C08FAA8u   /* and two side points */
#define ON_SCREEN_RET_3    0x8C08FAF8u

/* d2_game.c */
int d2_in_cutscene(sh4_ctx *c);

typedef struct { float game, written, applied; int known; } aspect_state;
static struct {
    int log;
    aspect_state a;      /* the value in RAM: the game's, what we wrote, the factor */
    aspect_state prev;   /* before the last njSetAspect (the render-to-texture restore goes back to it) */
    float want;          /* the factor wanted for the guest now */
    int zoom;            /* the guest is at 4:3 for the cutscene zoom */
    uint64_t marks;      /* njProjectScreen results widened (log) */
    float dist_seen;     /* njSetCamera's last distance (log) */
    struct {             /* D2's on-screen test, the call running now */
        uint32_t obj;    /* its r4 (log) */
        uint32_t out_x;  /* its r5: where it hands the centre's x back */
        int kept;        /* the centre's x kept the guest's (to widen at the exit) */
        float cx, wide;  /* that projection's centre and factor */
        uint64_t n;      /* (log) */
    } os;
} W = {.want = 1.f};

static float wide_rdf(sh4_ctx *c, uint32_t a) { uint32_t u = sh4_read32(c, a); float f; memcpy(&f, &u, 4); return f; }
static void wide_wrf(sh4_ctx *c, uint32_t a, float f) { uint32_t u; memcpy(&u, &f, 4); sh4_write32(c, a, u); }
static uint64_t vblank(void) { return holly_raise_count(0, 3); }

static void log_init(void) {
    static int done;
    if (done) return;
    done = 1;
    const char *e = getenv("ILLBLEED_D2_WIDE_LOG");
    W.log = e && *e ? atoi(e) : 0;
}

/* the factor the guest's projection should have now */
static float want_factor(sh4_ctx *c, int *zoom) {
    float w = pvr_wide_factor();
    *zoom = 0;
    if (!(w > 1.f)) return 1.f;
    if (g_hostopt.cutscene_zoom && c && c->ram && d2_in_cutscene(c)) {
        *zoom = 1;
        return 1.f;
    }
    return w;
}

/* the value in RAM to the wanted factor, if it is ours */
static void wide_apply(sh4_ctx *c) {
    int zoom;
    float want = want_factor(c, &zoom);
    if (zoom != W.zoom && W.log)
        fprintf(stderr, "[d2 wide] vblank %llu: cutscene zoom %s\n", (unsigned long long)vblank(), zoom ? "on" : "off");
    W.want = want;
    W.zoom = zoom;
    if (!W.a.known || W.a.applied == want) return;
    float v = wide_rdf(c, NJ_ASPECT_X);
    if (v != W.a.written) return;   /* the game's render-to-texture value is in: the restore brings ours back */
    float nv = W.a.game / want;
    wide_wrf(c, NJ_ASPECT_X, nv);
    if (W.log)
        fprintf(stderr, "[d2 wide] vblank %llu: _nj_scr_aspect_x_ %.4f -> %.4f (x%.4f -> x%.4f)\n",
                (unsigned long long)vblank(), v, nv, W.a.applied, want);
    W.a.written = nv;
    W.a.applied = want;
}

/* njSetAspect(x FR4, y FR5): entry */
static void set_aspect(sh4_ctx *c) {
    float x = c->fr[4].f;
    if (c->pr == RTT_RESTORE_RET_1 || c->pr == RTT_RESTORE_RET_2) {
        /* the value saved before the texture's render: ours already */
        if (W.prev.known && x == W.prev.written) W.a = W.prev;
        else if (!(W.a.known && x == W.a.written)) W.a.known = 0;
        return;
    }
    int zoom;
    float want = want_factor(c, &zoom);
    W.want = want;
    W.zoom = zoom;
    W.prev = W.a;
    W.a.game = x;
    W.a.applied = want;
    W.a.written = want > 1.f ? x / want : x;
    W.a.known = 1;
    c->fr[4].f = W.a.written;
    if (W.log)
        fprintf(stderr, "[d2 wide] vblank %llu: njSetAspect(%.4f, %.4f) from 0x%08X: x %.4f\n", (unsigned long long)vblank(),
                x, c->fr[5].f, c->pr, W.a.written);
}

/* njProjectScreen(matrix r4, point r5, out r6): exit; x at *r6 (also in FR2) */
static void project_screen(sh4_ctx *c) {
    if (!W.a.known || !(W.a.applied > 1.f) || wide_rdf(c, NJ_ASPECT_X) != W.a.written) return;
    uint32_t out = c->r[6];
    float cx = wide_rdf(c, NJ_SCREEN + 12u), x = wide_rdf(c, out);
    if (c->pr == ON_SCREEN_RET_1 || c->pr == ON_SCREEN_RET_2 || c->pr == ON_SCREEN_RET_3) {
        /* D2's on-screen test: its 0..640 test sees the whole wide view */
        if (c->pr == ON_SCREEN_RET_1) {
            W.os.kept = 1;
            W.os.cx = cx;
            W.os.wide = W.a.applied;
        }
        return;
    }
    float nx = cx + (x - cx) * W.a.applied;
    wide_wrf(c, out, nx);
    if (c->fr[2].f == x) c->fr[2].f = nx;
    W.marks++;
    if (W.log >= 4)   /* every call: caller, x as projected and widened, y */
        fprintf(stderr, "[d2 wide] njProjectScreen %08X %.1f %.1f %.1f\n", c->pr, x, nx, wide_rdf(c, out + 4u));
    if (W.log >= 2 && (W.marks < 20 || W.marks % 600 == 0))
        fprintf(stderr, "[d2 wide] vblank %llu: njProjectScreen from 0x%08X: x %.1f -> %.1f (y %.1f)\n",
                (unsigned long long)vblank(), c->pr, x, nx, wide_rdf(c, out + 4u));
}

/* D2's on-screen test (object r4, out x r5, out y r6): entry */
static void on_screen_entry(sh4_ctx *c) {
    W.os.obj = c->r[4];
    W.os.out_x = c->r[5];
    W.os.kept = 0;
}

/* its exit: the centre's x it handed back (kept the guest's for its test)
 * widened about the centre, as njProjectScreen's other callers get it.  The
 * object behind the camera gets the screen centre (320, 240): kept 0. */
static void on_screen_exit(sh4_ctx *c) {
    if (!W.os.kept) return;
    W.os.kept = 0;
    uint32_t a = W.os.out_x;
    if (a < 0x8C000000u || a > 0x8CFFFFFCu) return;
    float x = wide_rdf(c, a), nx = W.os.cx + (x - W.os.cx) * W.os.wide;
    wide_wrf(c, a, nx);
    W.os.n++;
    if (W.log >= 3 || (W.log >= 2 && (W.os.n < 20 || W.os.n % 600 == 0)))
        fprintf(stderr, "[d2 wide] vblank %llu: on-screen test (object 0x%08X, out of view %u): x %.1f -> %.1f\n",
                (unsigned long long)vblank(), W.os.obj, sh4_read32(c, W.os.obj + 0x50u), x, nx);
}

/* the camera set-up (Ninja's njSetCamera, 0x8C126570): exit.  It sets the
 * screen distance from the camera's view angle as the horizontal one:
 * dist = w / _nj_scr_aspect_x_ / (2 tan(angle / 2)), so the divided factor
 * gave back the 4:3 width and cut the height (Vert-; 0x8C12679A, every frame
 * in play).  The distance goes back to the game's value. */
static void set_camera(sh4_ctx *c) {
    if (!W.a.known || !(W.a.applied > 1.f) || wide_rdf(c, NJ_ASPECT_X) != W.a.written) return;
    float d = wide_rdf(c, NJ_SCREEN), nd = d / W.a.applied;
    wide_wrf(c, NJ_SCREEN, nd);
    if (W.log >= 2 && d != W.dist_seen)
        fprintf(stderr, "[d2 wide] vblank %llu: njSetCamera from 0x%08X: dist %.3f -> %.3f\n", (unsigned long long)vblank(), c->pr, d, nd);
    W.dist_seen = d;
}

/* ---- 2D layers ---- */
#define LAYERS 64u
#define LAYER_VBLANKS 8u
static struct { uint32_t z; uint64_t vb; } g_layers[LAYERS];
static unsigned g_nlayer;

static void record_layer(float z) {
    if (!(z > 0.f) || !(z < 1e30f)) return;
    uint32_t u;
    memcpy(&u, &z, 4);
    uint64_t v = vblank();
    for (unsigned i = 0; i < LAYERS; i++)
        if (g_layers[i].z == u && g_layers[i].vb) { g_layers[i].vb = v; return; }
    unsigned k = g_nlayer++ % LAYERS;
    g_layers[k].z = u;
    g_layers[k].vb = v;
    if (W.log >= 3) fprintf(stderr, "[d2 wide] vblank %llu: 2D layer 1/w %.6g\n", (unsigned long long)v, z);
}

static void record_priority(float pri) {
    if (pri != 0.f) record_layer(1.f / fabsf(pri));
}

int d2_wide_2d_layer(float z) {
    if (g_sh4rt_game != SH4RT_GAME_D2) return 0;
    uint32_t u;
    memcpy(&u, &z, 4);
    uint64_t v = vblank();
    for (unsigned i = 0; i < LAYERS; i++)
        if (g_layers[i].z == u && g_layers[i].vb && v - g_layers[i].vb <= LAYER_VBLANKS) return 1;
    return 0;
}

/* ---- the rifle's scope ----
 * Looking through the scope the game draws the view in a circle with the
 * rest of the 4:3 screen black: an njDrawSprite2D from sub_8C0C8260 (returns
 * to 0x8C0C8360) and an njDrawPolygon2D from sub_8C0C868C (0x8C0C86F6), on
 * every frame of it and on no other (replay of report 202808: both from the
 * first frame until the circle starts to shrink on leaving; the mode mask's
 * 0x00400000 stays on another second, over the plain first-person view with
 * the rifle).  That mask is 2D, so it stops at the 4:3 edges and the wide
 * picture beside it showed the world; while the scope is drawn the renderer
 * blacks out everything outside the 4:3 centre (pvr_set_pillar). */
#define SCOPE_MASK_RET   0x8C0C8360u
#define SCOPE_SIGHT_RET  0x8C0C86F6u
#define SCOPE_VBLANKS    3u   /* drawn within this many vblanks: still up (the game draws at 30 or 60 per second) */
#define D2_STATE_PTR     0x8C2D1244u   /* the game's state block; its first word is the mode mask */
#define MODE_RIFLE_UP    0x00400000u   /* the mode mask's bit while the rifle is raised (d2_scope_pillar.txt) */
/* The same two draws also come with no rifle at all: walking into the
 * Mountain Hut (report 20261215-212633, vblanks 235797-235887, mode mask
 * 0x1002), where they darken the picture for the door's transition; taken
 * for the scope, the 3D beside the 4:3 centre went black (a 4:3 picture for
 * that second and a half).  So only draws with the rifle raised count. */
static uint32_t mode_mask(sh4_ctx *c) {
    uint32_t st = sh4_read32(c, D2_STATE_PTR);
    return st >= 0x8C000000u && st < 0x8D000000u - 4u ? sh4_read32(c, st) : 0;
}
static uint64_t g_scope_vb, g_not_scope_vb;
static void scope_seen(sh4_ctx *c) {
    uint64_t v = vblank();
    uint32_t m = mode_mask(c);
    if (!(m & MODE_RIFLE_UP)) {
        if (W.log && (!g_not_scope_vb || v - g_not_scope_vb > SCOPE_VBLANKS))
            fprintf(stderr, "[d2 wide] vblank %llu: the scope's mask draws without the rifle raised (mode 0x%08X): not the scope\n",
                    (unsigned long long)v, m);
        g_not_scope_vb = v;
        return;
    }
    if (W.log && (!g_scope_vb || v - g_scope_vb > SCOPE_VBLANKS))
        fprintf(stderr, "[d2 wide] vblank %llu: the rifle's scope is up (black beside the 4:3 centre)\n", (unsigned long long)v);
    g_scope_vb = v;
}
int d2_wide_pillar(void) {
    if (g_sh4rt_game != SH4RT_GAME_D2 || !g_scope_vb) return 0;
    if (vblank() - g_scope_vb <= SCOPE_VBLANKS) return 1;
    if (W.log) fprintf(stderr, "[d2 wide] vblank %llu: the rifle's scope is down\n", (unsigned long long)vblank());
    g_scope_vb = 0;
    return 0;
}

/* njDrawTexture(vertices r4, count r5, ...): NJS_TEXTURE_VTX {x, y, z, u, v, col}, 24 bytes */
static void draw_texture(sh4_ctx *c) {
    uint32_t p = c->r[4], n = c->r[5];
    if (p < 0x8C000000u || p >= 0x8D000000u || n > 64) return;
    for (uint32_t i = 0; i < n; i++) {
        float z = wide_rdf(c, p + 24u * i + 8u);
        record_layer(z);
        if (z > 0.f) record_layer(1.f / z);
    }
}

int d2_wide_hook(sh4_ctx *c, uint32_t addr) {
    switch (addr) {
    case NJ_SET_ASPECT: log_init(); set_aspect(c); return 1;
    case NJ_DRAW_POLYGON_2D:
    case NJ_DRAW_SPRITE_2D:
        if (c->pr == SCOPE_MASK_RET || c->pr == SCOPE_SIGHT_RET) scope_seen(c);
        record_priority(c->fr[4].f);
        return 1;
    case NJ_DRAW_TEXTURE: draw_texture(c); return 1;
    case D2_ON_SCREEN: on_screen_entry(c); return 1;
    default: return 0;
    }
}

int d2_wide_hook_exit(sh4_ctx *c, uint32_t addr) {
    switch (addr) {
    case NJ_PROJECT_SCREEN: project_screen(c); return 1;
    case NJ_SET_CAMERA: set_camera(c); return 1;
    case D2_ON_SCREEN: on_screen_exit(c); return 1;
    default: return 0;
    }
}

/* d2_game.c: the per-frame function's entry */
void d2_wide_frame(sh4_ctx *c) {
    log_init();
    wide_apply(c);
}

/* ---- the cutscene zoom ---- */
#define LETTERBOX_LINES 352.f   /* the picture between the bars: 640 x 352 (1.82:1) */
static float zoom_now(void) {
    if (g_sh4rt_game != SH4RT_GAME_D2 || !W.zoom) return 1.f;
    float wide = pvr_wide_factor();
    if (!(wide > 1.f)) return 1.f;
    float z = 480.f / LETTERBOX_LINES;
    if (z > wide * 1.04f) z = wide * 1.04f;
    return z;
}
float d2_wide_render_zoom(void) {
    static float last = 1.f;
    float z = zoom_now();
    if ((z != last && W.log) || W.log >= 4)
        fprintf(stderr, "[d2 wide] vblank %llu: render zoom x%.4f\n", (unsigned long long)vblank(), z);
    last = z;
    return z;
}

/* ---- save states ---- */
void d2_wide_state_get(float *applied, int32_t *known, float *written) {
    *applied = W.a.known ? W.a.applied : 1.f;
    *known = W.a.known;
    *written = W.a.written;
}

/* the state's value back to the game's (the factor it was saved at), then
 * this run's factor at the next frame */
void d2_wide_state_loaded(sh4_ctx *c, float applied, int32_t known, float written) {
    W.prev.known = 0;
    W.a.known = 0;
    if (!known || !c || !c->ram) return;
    float v = wide_rdf(c, NJ_ASPECT_X);
    if (v != written) return;
    W.a.game = applied > 1.f ? v * applied : v;
    W.a.written = v;
    W.a.applied = applied;
    W.a.known = 1;
    wide_apply(c);
}

