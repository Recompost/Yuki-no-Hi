/* Right-stick free camera (hostopt.h), inside the game's own camera.
 *
 * The game's camera (findings skill, illbleed.md "Camera"): the per-mode
 * functions place the desired eye in 0x8C1A51DC (orbit setter FUN_8C0645AA:
 * eye = target + rotY(yaw) * (0, 0, -dist), eye height = target height),
 * then the stage's per-frame code calls FUN_8C03D918 (return address
 * 0x8C0685F4), which calls FUN_8C0641A0.  That function first builds the
 * view from the CURRENT eye/target at 0x8C1A5140 (rotX +0x18 clamped to
 * +-*(0x8C1A49F8), rotY +0x1C, the view matrix 0x8C1A5164 that Ninja draws
 * and culls with), then moves the current eye toward the desired one by
 * min(speed, distance) (speed = *(0x8C1A49EC) * *(0x8C1A4E60), 0 when
 * FUN_8C03D918's argument is non-zero), and the target likewise.
 *
 * The hook (config/hooks.txt -> sh4rt_hook at the entry of FUN_8C03D918,
 * oracle.c -> freecam_hook) replaces the current eye with the eye rotated
 * about the target by the yaw/pitch offsets and scaled by the distance
 * offset, so the view, the culling and the LOD all use the moved camera.
 * The game's own eye is kept on the side: the hook computes the smoothing
 * step the game would have made from it (the same float operations, in the
 * same order: FUN_8C0EC7CC's distance, min, the per-axis s * (d - e) + e)
 * and puts that back at the next entry, unless the game wrote a new eye in
 * the meantime (snap).  At zero the hook only restores and then does
 * nothing, so with the option off guest state is exactly vanilla.
 *
 * Manual camera: once the right stick is used, the player owns the camera
 * yaw.  The game's follow (every mode turns its eye toward the back of the
 * player; mode 0 steps the yaw at 0x8C1A4970+0x2C toward the player heading
 * + 0x8000 by at most 2912 a frame, and the eye trails the moving player)
 * would keep swinging the view under our offset, so while the camera is
 * manual the hook measures how far the game's own eye turned about the
 * target since the last frame and takes that turn back out of the yaw
 * offset: the view keeps the world direction the player gave it.  Nothing
 * extra is written to guest memory.  The game's follow comes back once the
 * stick has been idle for freecam_follow_delay seconds (0 = never) or at
 * once on LT; then the offsets ease back to zero (freecam_mode = return) or
 * stay (hold).
 *
 * Inactive (offsets dropped) in the forced camera modes >= 4, when the
 * player is not walking freely (cheats_player_free: cutscenes, menus,
 * message boxes, the intro), while 0x8C1A41E8 != 0 (the
 * game also refuses camera-mode changes then: events), and for every other
 * caller of FUN_8C03D918 (boss and special scenes).
 *
 * Input: XInput right stick: X yaw, Y pitch; with the right stick pressed
 * (RS), Y moves the camera nearer/farther.  LT (the game's recentre on L)
 * also clears the offsets, and so does an R3 click (RS pressed and released
 * without the stick: freecam_recentre_request, which also gives the game its
 * L; in the first-person free look it re-centres the look).  Tests: ILLBLEED_FREECAM_STICK="v:x,y[,n];..."
 * holds the stick at (x, y) in -1..1 (and RS when a fourth field ",d" is
 * given, LT when it is ",L") for n vblanks (default 1) from vblank v; ILLBLEED_FREECAM_LOG=1 logs
 * the offsets and the eye once a second while they are not zero.
 */
#include "hostopt.h"
#include "replay.h"
#include "sh4rt.h"
#include "kbm.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HOOK_CAMERA   0x8C03D918u
#define CALL_STAGE    0x8C0685F4u   /* return address of the stage per-frame call */
#define CAM_CUR       0x8C1A5140u   /* eye xyz, target xyz +0xC */
#define CAM_DESIRED   0x8C1A51DCu
#define CAM_SPEED     0x8C1A49ECu   /* eye smoothing speed (FUN_8C03D918 arg 0) */
#define CAM_SPEED_K   0x8C1A4E60u   /* speed factor */
#define CAM_PITCH_LIM 0x8C1A49F8u   /* rotX clamp (Ninja angle) */
#define DIST_EPS      0x8C0EC808u   /* FUN_8C0EC7CC: squared distance below this = 0 */
#define CAM_MODE      0x8C1A397Au
#define CAM_LOCK      0x8C1A41E8u

#define PI_F 3.14159265f
#define RAD_PER_ANG (2.f * PI_F / 65536.f)

/* first-person free look (see freelook_hook) */
#define FP_MODE      4
#define FP_STRUCT    0x8C1A4950u
#define FP_PLAYER_ST 0x8C168220u
#define FL_SOFT_P    0x1800        /* game clamp 0x2000 */
#define FL_SOFT_Y    0x2955        /* game clamp 0x3555 */
#define FL_PITCH     0x3555        /* +-75 degrees in total (the view's rotX clamp is 0x38E3) */
#define NINJA_PER_RAD (65536.f / (2.f * PI_F))

static struct {
    float yaw, pitch, dist;          /* offsets: radians, radians, log scale */
    int tracking;                    /* we displaced the eye at the last entry */
    float pred[3];                   /* what the eye will be after the game's smoothing of ours */
    float next[3];                   /* the game's own eye after its smoothing */
    int idle;                        /* vblanks without stick input */
    int manual;                      /* the stick turned the camera; the game's follow is held off */
    int have_gy;                     /* gy is valid (last hook frame was in play) */
    float gy;                        /* the game's eye yaw about the target at the last hook */
    int active;
    const char *why;
    uint64_t log_v;
    uint32_t stage;                  /* area id: a change (load, door) resets the offsets */
} F;

static struct {
    float right, up;                 /* the turn for the next camera hook (radians) */
    float acc_y, acc_p;              /* sub-unit remainder (Ninja angles) */
    int active;                      /* the free look ran at the last hook */
    unsigned rebased;                /* times an offset was moved into the base */
    unsigned unread;                 /* vblanks since a camera hook took right/up */
    int recentre;                    /* R3 / the re-centre key: look back to where the view opened */
    int have_base0;                  /* base0 is this view's: kept until the first-person view ends */
    int32_t bp0, by0;                /* the game's base pitch / yaw as the view opened (before any rebase) */
} FP;

/* R3's re-centre (freecam_recentre_request): the game's L for this many
 * vblanks, as a short press (the game reads the pad once a frame) */
#define RECENTRE_VBLANKS 6
static int g_recentre_req;
static uint64_t g_recentre_until;   /* the right-stick camera's offsets stay cleared until then */
/* the turn is only taken by the stage camera's hook (camera_hook: pr ==
 * CALL_STAGE); with no hook for this many vblanks (a pause, a boss or event
 * camera) only the newest vblank's turn is kept, so the view never jumps by
 * the sum when the hook comes back */
#define FP_UNREAD_MAX 4

/* test schedule */
typedef struct { uint64_t v, n; float x, y; int rs, lt; } stick_item;
static stick_item *g_sched;
static int g_nsched, g_sched_init, g_log;

static float fc_rdf(sh4_ctx *c, uint32_t a) { float v; memcpy(&v, c->ram + SH4_RAM_OFF(a), 4); return v; }
static void fc_wrf(sh4_ctx *c, uint32_t a, float v) { memcpy(c->ram + SH4_RAM_OFF(a), &v, 4); }
static uint32_t fc_rd32(sh4_ctx *c, uint32_t a) { uint32_t v; memcpy(&v, c->ram + SH4_RAM_OFF(a), 4); return v; }

static void sched_init(void) {
    g_sched_init = 1;
    const char *e = getenv("ILLBLEED_FREECAM_LOG");
    g_log = e && *e && *e != '0';
    e = getenv("ILLBLEED_FREECAM_STICK");
    if (!e || !*e) return;
    const char *p = e;
    while (*p) {
        stick_item it = {0, 1, 0.f, 0.f, 0, 0};
        char *end;
        it.v = strtoull(p, &end, 10);
        if (*end != ':') break;
        p = end + 1;
        it.x = strtof(p, &end);
        if (*end != ',') break;
        p = end + 1;
        it.y = strtof(p, &end);
        p = end;
        if (*p == ',') { it.n = strtoull(p + 1, &end, 10); p = end; }
        if (*p == ',') {   /* a fourth field: L = LT (recentre), anything else = RS held */
            p++;
            if (*p == 'L' || *p == 'l') it.lt = 1;
            else it.rs = 1;
            while (*p && *p != ';') p++;
        }
        g_sched = (stick_item *)realloc(g_sched, sizeof *g_sched * (size_t)(g_nsched + 1));
        if (!g_sched) { g_nsched = 0; return; }
        g_sched[g_nsched++] = it;
        while (*p == ';' || *p == ' ') p++;
    }
    fprintf(stderr, "[freecam] test stick schedule: %d item(s)\n", g_nsched);
}

/* the right stick this vblank: test schedule, else the host pad */
static int stick(uint64_t v, float *x, float *y, int *rs, int *lt) {
    *x = *y = 0.f;
    *rs = *lt = 0;
    if (g_nsched) {
        for (int i = 0; i < g_nsched; i++)
            if (v >= g_sched[i].v && v < g_sched[i].v + g_sched[i].n) {
                *x = g_sched[i].x;
                *y = g_sched[i].y;
                *rs = g_sched[i].rs;
                *lt = g_sched[i].lt;
                return 1;
            }
        return 1;
    }
    const host_pad *p = &g_host_pad;
    /* a menu that does not pause (the Shift+F1 developer menu, the
     * first-launch question) is driven with the pad: the right stick and LT
     * are not the camera's then, as the game's pad is idle too */
    if (!p->connected || g_hostopt_capture) return 0;
    const float dz = 8689.f;
    float rx = p->rx, ry = p->ry, m = sqrtf(rx * rx + ry * ry);
    if (m > dz) {
        float s = (m - dz) / (32767.f - dz);
        if (s > 1.f) s = 1.f;
        *x = rx / m * s;
        *y = ry / m * s;   /* XInput: up is positive */
    }
    *rs = (p->buttons & 0x0080) != 0;
    *lt = p->lt > 128;
    return 1;
}

void freecam_reset(void) {
    F.yaw = F.pitch = F.dist = 0.f;
    F.idle = 0;
    F.manual = 0;
}

/* After a state load (cheats_state_loaded).  The camera hook's bookkeeping
 * (the game's own eye kept on the side, the predicted displaced eye, the
 * game's last yaw, the first-person turn) belongs to the old timeline: kept,
 * it could put the old timeline's eye into the loaded one.  It is dropped
 * with the offsets, so the view starts from the game's camera.  A state
 * saved while the camera was turned holds the displaced eye in guest RAM
 * (the hook writes it there); after the load the game's own smoothing moves
 * it toward its desired eye (a short glide), also with the option off.
 * With the option never on, all of this is zero already. */
void freecam_state_loaded(void) {
    freecam_reset();
    F.tracking = 0;
    F.have_gy = 0;
    F.stage = 0;
    FP.right = FP.up = 0.f;
    FP.acc_y = FP.acc_p = 0.f;
    FP.unread = 0;
    FP.recentre = FP.have_base0 = 0;
    g_recentre_req = 0;
    g_recentre_until = 0;
}

void freecam_recentre_request(void) { g_recentre_req = 1; }

/* An R3 click (padc_r3_step), at the vblank after it.  The game's L only
 * where L re-centres the camera (FUN_8C03D9CA: camera modes 0-3, no event:
 * illbleed.md "Camera") and the player is in control, so R3 never puts an L
 * into a menu, a cutscene or the first-person view.  There, and through the
 * same L filter as the pad's own L (hostpad.c), it is exactly a short L
 * press: the game turns its camera behind Eriko, and the right-stick
 * camera's offsets are cleared as for LT (freecam_vblank).  In the
 * first-person view the free look (when on) goes back to where the view
 * opened (freelook_hook). */
static void recentre_click(sh4_ctx *c, uint64_t v) {
    if (!c || !c->ram) return;
    int mode = c->ram[SH4_RAM_OFF(CAM_MODE)];
    if (mode == FP_MODE) {
        if (g_hostopt.cam1p_freelook) FP.recentre = 1;
        fprintf(stderr, "[freecam] R3 at vblank %llu: %s\n", (unsigned long long)v,
                g_hostopt.cam1p_freelook ? "first-person look re-centred" : "first person, free look off: nothing");
        return;
    }
    const char *why = mode >= 4 ? "forced camera mode" : !cheats_player_free(c) ? "player not in control"
                    : fc_rd32(c, CAM_LOCK) != 0 ? "event camera" : NULL;
    if (why) {
        fprintf(stderr, "[freecam] R3 at vblank %llu: no re-centre (%s)\n", (unsigned long long)v, why);
        return;
    }
    hostopt_recentre_pulse(v, RECENTRE_VBLANKS);
    g_recentre_until = v + RECENTRE_VBLANKS;
    fprintf(stderr, "[freecam] R3 at vblank %llu: re-centre (the game's L for %d vblanks)\n", (unsigned long long)v,
            RECENTRE_VBLANKS);
}

/* per vblank: stick and mouse -> offsets (third person) or the first-person
 * free look's turn for the next camera hook */
void freecam_vblank(sh4_ctx *c) {
    if (!g_sched_init) sched_init();
    uint64_t v = holly_raise_count(0, 3);
    float x, y, mdx, mdy;
    int rs, lt;
    if (!stick(v, &x, &y, &rs, &lt)) x = y = 0.f;
    /* the host's stick, buttons and R3 click through the bug report's replay tape (replay.h) */
    replay_tape_f2(RP_CAM_STICK, &x, &y);
    {
        uint64_t k = replay_tape(RP_CAM_BUTTONS, (uint64_t)(rs != 0) | (uint64_t)(lt != 0) << 1 | (uint64_t)(g_recentre_req != 0) << 2);
        rs = (int)(k & 1);
        lt = (int)(k >> 1 & 1);
        g_recentre_req = (int)(k >> 2 & 1);
    }
    static int key_was;
    int key = kbm_recentre_held() && !hostopt_capture_game();   /* the key bound to L (not under a menu) */
    int key_press = key && !key_was;
    key_was = key;
    if (key) lt = 1;
    if (g_recentre_req) {
        g_recentre_req = 0;
        recentre_click(c, v);
    }
    if (v < g_recentre_until) lt = 1;   /* R3's L: the offsets go as with LT */
    else g_recentre_until = 0;
    kbm_mouse_delta(&mdx, &mdy);
    /* stick_camera_sensitivity scales the stick's rates only; the mouse is an
     * angle per count (mouse_sensitivity, kbm_mouse_angles) */
    const float dt = 1.f / 60.f, k = (float)g_hostopt.stick_cam_sens / 100.f;
    int first = c && c->ram && c->ram[SH4_RAM_OFF(CAM_MODE)] == FP_MODE;
    if (!first) FP.have_base0 = 0;   /* the next first-person view takes its own */
    if (first) {   /* first person: the free look turns (applied in the camera hook) */
        if (key_press && g_hostopt.cam1p_freelook) FP.recentre = 1;   /* the re-centre key as R3 */
        if (++FP.unread > FP_UNREAD_MAX) {
            FP.unread = FP_UNREAD_MAX;
            FP.right = FP.up = 0.f;
        }
        if (g_hostopt.cam1p_freelook) {
            float r, u;
            kbm_mouse_angles(mdx, mdy, g_hostopt.mouse_sens, g_hostopt.mouse_invert_y, &r, &u);
            /* the right stick like the game's stick: x right turns right, y up
             * looks down (the Dreamcast's way) unless cam1p_invert_y */
            float sx = g_hostopt.cam1p_invert_x ? -x : x, sy = g_hostopt.cam1p_invert_y ? y : -y;
            FP.right += r + sx * 2.4f * dt * k;
            FP.up += u + sy * 1.4f * dt * k;
        }
        if (g_hostopt.freecam) freecam_reset();
        return;
    }
    FP.right = FP.up = 0.f;
    if (!g_hostopt.freecam) { freecam_reset(); return; }
    if (lt) { freecam_reset(); return; }
    float mr, mu;
    kbm_mouse_angles(mdx, mdy, g_hostopt.mouse_sens, g_hostopt.mouse_invert_y, &mr, &mu);
    int moved = x != 0.f || y != 0.f || mr != 0.f || mu != 0.f;
    if (moved) {
        F.idle = 0;
        F.manual = 1;
        if (g_hostopt.cam3p_invert_x) x = -x;
        F.yaw -= x * 2.4f * dt * k;                     /* ~140 degrees/s at full tilt */
        if (rs) F.dist -= y * 1.2f * dt * k;              /* up = nearer */
        else F.pitch += (g_hostopt.cam3p_invert_y ? y : -y) * 1.4f * dt * k;   /* up = look up (eye lower) */
        F.yaw -= mr;                                      /* the mouse: an angle, not a rate */
        F.pitch -= mu;
        if (F.yaw > PI_F) F.yaw -= 2.f * PI_F;
        if (F.yaw < -PI_F) F.yaw += 2.f * PI_F;
        if (F.pitch > 1.2f) F.pitch = 1.2f;
        if (F.pitch < -1.2f) F.pitch = -1.2f;
        if (F.dist > 1.0f) F.dist = 1.0f;
        if (F.dist < -1.2f) F.dist = -1.2f;
        return;
    }
    if (F.manual) {   /* the game's follow resumes after freecam_follow_delay seconds idle (0 = never) */
        int delay = g_hostopt.freecam_follow_delay * 60;
        if (delay > 0 && ++F.idle >= delay) F.manual = 0;
    }
    if (!F.manual && g_hostopt.freecam_mode == FREECAM_RETURN) {
        F.yaw *= 0.92f;   /* ease back over ~0.4 s */
        F.pitch *= 0.92f;
        F.dist *= 0.92f;
        if (fabsf(F.yaw) < 1e-3f && fabsf(F.pitch) < 1e-3f && fabsf(F.dist) < 1e-3f) F.yaw = F.pitch = F.dist = 0.f;
    }
}

/* FUN_8C0641A0's eye step, float for float (see the top) */
static void fc_smooth(sh4_ctx *c, float e[3], const float d[3], float speed) {
    if (!(speed > 0.f)) return;
    float d1 = e[1] - d[1], d0 = e[0] - d[0], d2 = e[2] - d[2];
    float sum = d1 * d1;
    sum = d0 * d0 + sum;
    sum = d2 * d2 + sum;
    float len = fc_rdf(c, DIST_EPS) > sum ? 0.f : sqrtf(sum);
    if (!(len > 0.f)) return;
    if (speed > len) speed = len;
    float s = speed / len;
    for (int k = 0; k < 3; k++) {
        float diff = d[k] - e[k];
        float t = s * diff;
        e[k] = t + e[k];
    }
}

static int near3(const float *a, const float *b) {
    for (int k = 0; k < 3; k++) {
        float m = fabsf(a[k]) > fabsf(b[k]) ? fabsf(a[k]) : fabsf(b[k]);
        if (fabsf(a[k] - b[k]) > 1e-4f * (m > 1.f ? m : 1.f)) return 0;
    }
    return 1;
}

/* ---- first-person free look (cam1p_freelook) ----
 * The game's first-person camera (mode 4, function 0x8C03EF44, findings skill
 * illbleed.md "First-person free look") keeps its look in the camera struct
 * 0x8C1A4950: +0 the phase (4 = looking), +4/+8 the current pitch/yaw
 * offset, +0xC/+0x10 the target offset the stick moves (the player task),
 * +0x14/+0x18 the base pitch/yaw (the camera's rotX/rotY when the view
 * opened).  Each frame it clamps the TARGET offset to pitch +-0x2000 (45
 * deg) and yaw +-0x3555 (75 deg), eases the current one a quarter of the way
 * to it, and places the eye looking at base + current.  The Horror Monitor's
 * spot search (sub_8C037CD4 from sub_8C057A8A) aims at base + target.
 *
 * Here, after each frame's camera: the mouse / right-stick turn goes into
 * target and current alike (no lag), then any target offset beyond a soft
 * limit inside the game's clamp is moved into the base (base += e, target -=
 * e, current -= e).  Neither the view (base + current) nor the search (base +
 * target) changes, and the clamp never bites: yaw is unlimited and pitch is
 * held to +-FL_PITCH of the level in total.  Within the vanilla range nothing
 * is written.  Leaving the view uses base + current for the third-person
 * camera (as the game does); opening it again starts from the game's own
 * defaults (it zeroes the offsets and takes a new base). */

static int32_t rds(sh4_ctx *c, uint32_t a) { return (int32_t)fc_rd32(c, a); }
static void wrs(sh4_ctx *c, uint32_t a, int32_t v) { uint32_t u = (uint32_t)v; memcpy(c->ram + SH4_RAM_OFF(a), &u, 4); }

static void freelook_hook(sh4_ctx *c) {
    float right = FP.right, up = FP.up;
    FP.right = FP.up = 0.f;
    FP.unread = 0;
    FP.active = 0;
    if (!g_hostopt.cam1p_freelook || c->ram[SH4_RAM_OFF(CAM_MODE)] != FP_MODE || fc_rd32(c, FP_STRUCT) != 4 ||
        c->ram[SH4_RAM_OFF(FP_PLAYER_ST)] != 7 || !cheats_player_free(c)) {
        FP.acc_y = FP.acc_p = 0.f;
        FP.recentre = 0;   /* not looking (the view opening or closing, an event): no re-centre later */
        return;
    }
    FP.active = 1;
    int32_t cp = rds(c, FP_STRUCT + 4), cy = rds(c, FP_STRUCT + 8), tp = rds(c, FP_STRUCT + 0xC),
            ty = rds(c, FP_STRUCT + 0x10), bp = rds(c, FP_STRUCT + 0x14), by = rds(c, FP_STRUCT + 0x18);
    const int32_t cp0 = cp, cy0 = cy, tp0 = tp, ty0 = ty, bp0 = bp, by0 = by;
    if (!FP.have_base0) {   /* the first look of this view: the game's own base, nothing rebased yet */
        FP.have_base0 = 1;
        FP.bp0 = bp;
        FP.by0 = by;
    }
    if (FP.recentre) {
        /* back to where the view opened: the base as the game took it, the
         * look target at its centre, and the current look moved into the new
         * base's terms so the view does not jump (the game eases current to
         * target a quarter a frame, as when its own stick returns to centre).
         * The yaw the short way round; the pitch stays within +-FL_PITCH. */
        FP.recentre = 0;
        int32_t vy = by + cy, vp = bp + cp;
        by = FP.by0;
        bp = FP.bp0;
        cy = (int32_t)(int16_t)(uint16_t)(uint32_t)(vy - by);
        cp = vp - bp;
        ty = tp = 0;
        right = up = 0.f;
        FP.acc_y = FP.acc_p = 0.f;
    }
    /* the turn: right = yaw down (the game's x right lowers the yaw), up = pitch up */
    FP.acc_y -= right * NINJA_PER_RAD;
    FP.acc_p += up * NINJA_PER_RAD;
    int32_t dy = (int32_t)FP.acc_y, dp = (int32_t)FP.acc_p;   /* whole Ninja units; the rest carries */
    FP.acc_y -= (float)dy;
    FP.acc_p -= (float)dp;
    ty += dy; cy += dy;
    tp += dp; cp += dp;
    /* pitch: within +-FL_PITCH of level in total (view and search) */
    if (bp + tp > FL_PITCH) { cp -= bp + tp - FL_PITCH; tp = FL_PITCH - bp; }
    if (bp + tp < -FL_PITCH) { cp += -FL_PITCH - (bp + tp); tp = -FL_PITCH - bp; }
    if (bp + cp > FL_PITCH) cp = FL_PITCH - bp;
    if (bp + cp < -FL_PITCH) cp = -FL_PITCH - bp;
    /* beyond the soft limits: into the base */
    if (ty > FL_SOFT_Y || ty < -FL_SOFT_Y) {
        int32_t e = ty > 0 ? ty - FL_SOFT_Y : ty + FL_SOFT_Y;
        by += e; ty -= e; cy -= e;
        by = (int32_t)(int16_t)(uint16_t)(uint32_t)by;   /* a Ninja angle (wraps) */
        FP.rebased++;
    }
    if (tp > FL_SOFT_P || tp < -FL_SOFT_P) {
        int32_t e = tp > 0 ? tp - FL_SOFT_P : tp + FL_SOFT_P;
        bp += e; tp -= e; cp -= e;
        FP.rebased++;
    }
    if (cp != cp0) wrs(c, FP_STRUCT + 4, cp);
    if (cy != cy0) wrs(c, FP_STRUCT + 8, cy);
    if (tp != tp0) wrs(c, FP_STRUCT + 0xC, tp);
    if (ty != ty0) wrs(c, FP_STRUCT + 0x10, ty);
    if (bp != bp0) wrs(c, FP_STRUCT + 0x14, bp);
    if (by != by0) wrs(c, FP_STRUCT + 0x18, by);
}

static void camera_hook(sh4_ctx *c) {
    if (c->pr != CALL_STAGE) return;   /* boss / special scenes keep their camera */
    float e[3], t[3], d[3];
    for (int k = 0; k < 3; k++) {
        e[k] = fc_rdf(c, CAM_CUR + 4u * (uint32_t)k);
        t[k] = fc_rdf(c, CAM_CUR + 0xCu + 4u * (uint32_t)k);
        d[k] = fc_rdf(c, CAM_DESIRED + 4u * (uint32_t)k);
    }
    /* 1. the game's own eye back, unless the game moved it itself */
    if (F.tracking) {
        F.tracking = 0;
        if (near3(e, F.pred)) {
            memcpy(e, F.next, sizeof e);
            for (int k = 0; k < 3; k++) fc_wrf(c, CAM_CUR + 4u * (uint32_t)k, e[k]);
        }
    }
    freelook_hook(c);
    F.active = 0;
    F.why = NULL;
    if (!g_hostopt.freecam) { F.why = "off"; return; }
    int mode = c->ram[SH4_RAM_OFF(CAM_MODE)];
    if (mode >= 4) F.why = "forced camera mode";
    else if (!cheats_player_free(c)) F.why = "player not in control";
    else if (fc_rd32(c, CAM_LOCK) != 0) F.why = "event camera";
    if (F.why) { freecam_reset(); F.have_gy = 0; return; }
    uint32_t stage = fc_rd32(c, 0x8C1A3968u);
    if (stage != F.stage) { F.stage = stage; freecam_reset(); F.have_gy = 0; return; }
    /* manual camera: take the game's own turn of the eye about the target out
     * of the yaw offset (a jump of more than ~20 degrees is a camera cut) */
    float gvx = e[0] - t[0], gvz = e[2] - t[2];
    if (gvx * gvx + gvz * gvz > 1e-6f) {
        float gy = atan2f(gvx, gvz);
        if (F.have_gy && F.manual) {
            float dy = gy - F.gy;
            if (dy > PI_F) dy -= 2.f * PI_F;
            if (dy < -PI_F) dy += 2.f * PI_F;
            if (fabsf(dy) < 0.35f) {
                F.yaw -= dy;
                if (F.yaw > PI_F) F.yaw -= 2.f * PI_F;
                if (F.yaw < -PI_F) F.yaw += 2.f * PI_F;
            }
        }
        F.gy = gy;
        F.have_gy = 1;
    } else {
        F.have_gy = 0;
    }
    if (F.yaw == 0.f && F.pitch == 0.f && F.dist == 0.f) return;

    /* 2. where the game's eye goes this frame */
    float speed = (int16_t)c->r[4] == 0 ? fc_rdf(c, CAM_SPEED) * fc_rdf(c, CAM_SPEED_K) : 0.f;
    memcpy(F.next, e, sizeof e);
    fc_smooth(c, F.next, d, speed);

    /* 3. the displaced eye: rotate (e - t) about t, scale its length */
    float vx = e[0] - t[0], vy = e[1] - t[1], vz = e[2] - t[2];
    float h = sqrtf(vx * vx + vz * vz), r = sqrtf(vx * vx + vy * vy + vz * vz);
    if (!(r > 1e-3f)) return;
    float yaw = atan2f(vx, vz) + F.yaw;
    float el = atan2f(vy, h) + F.pitch;
    float lim = (float)(int32_t)fc_rd32(c, CAM_PITCH_LIM) * RAD_PER_ANG;
    if (!(lim > 0.05f && lim < 1.5f)) lim = 1.4f;
    lim *= 0.97f;
    if (el > lim) el = lim;
    if (el < -0.25f) el = -0.25f;   /* not far below the target: the ground */
    float r2 = r * expf(F.dist);
    float ne[3] = {t[0] + r2 * cosf(el) * sinf(yaw), t[1] + r2 * sinf(el), t[2] + r2 * cosf(el) * cosf(yaw)};
    for (int k = 0; k < 3; k++) fc_wrf(c, CAM_CUR + 4u * (uint32_t)k, ne[k]);
    memcpy(F.pred, ne, sizeof ne);
    fc_smooth(c, F.pred, d, speed);
    F.tracking = 1;
    F.active = 1;
    if (g_log) {
        uint64_t v = holly_raise_count(0, 3);
        if (v >= F.log_v + 60) {
            F.log_v = v;
            fprintf(stderr, "[freecam] v=%llu yaw %+.1f pitch %+.1f dist x%.2f: eye (%.1f %.1f %.1f) -> (%.1f %.1f %.1f), target (%.1f %.1f %.1f)\n",
                    (unsigned long long)v, F.yaw * 57.29578f, F.pitch * 57.29578f, expf(F.dist), e[0], e[1], e[2], ne[0],
                    ne[1], ne[2], t[0], t[1], t[2]);
        }
    }
}

int freecam_hook(sh4_ctx *c, uint32_t addr) {
    if (addr != HOOK_CAMERA) return 0;
    if (c && c->ram) camera_hook(c);
    return 1;
}

void freecam_get_status(freecam_status *s) {
    s->fl_active = FP.active;
    s->fl_rebased = FP.rebased;
    s->yaw = F.yaw;
    s->pitch = F.pitch;
    s->dist = expf(F.dist);
    s->active = F.active;
    s->why_off = F.why;
}
