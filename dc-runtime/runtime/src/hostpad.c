/* Pad remapping (hostopt.h): XInput face/shoulder/Start/thumb buttons to
 * Dreamcast buttons.  The default mapping is the one maple_input.c always
 * had: A/B/X/Y -> A/B/X/Y, Start -> Start, LB/RB -> L/R pulled fully. */
#include "hostopt.h"
#include "replay.h"
#include "padcombo.h"
#include "gamedesc.h"

volatile int g_hostopt_capture;
host_pad g_host_pad;

int hostopt_capture_game(void) { return (int)replay_tape(RP_CAPTURE, g_hostopt_capture != 0); }

/* Dreamcast condition bits (active low on the wire; set = pressed here) */
#define DC_C     (1u << 0)
#define DC_B     (1u << 1)
#define DC_A     (1u << 2)
#define DC_START (1u << 3)
#define DC_UP    (1u << 4)
#define DC_DOWN  (1u << 5)
#define DC_LEFT  (1u << 6)
#define DC_RIGHT (1u << 7)
#define DC_Z     (1u << 8)
#define DC_Y     (1u << 9)
#define DC_X     (1u << 10)
#define DC_D     (1u << 11)

static const uint16_t k_xi_bits[XB_COUNT] = {0x1000, 0x2000, 0x4000, 0x8000, 0x0100, 0x0200, 0x0010, 0x0040, 0x0080};

/* L (LT, and LB whatever it is mapped to) never reaches the game while Back
 * is held, nor afterwards until it is let go: L re-centres the camera, and a
 * Back + L chord (Steam Input, a shortcut) should not (padcombo.h).  The
 * scripted pad (maple_input.c) goes through the same filter.  R3 is not a
 * Dreamcast button (map_rs = none by default): XB_RTHUMB maps it only when
 * the player maps it; otherwise its click re-centres (freecam.c). */
static int g_l_blocked;
int hostopt_l_blocked(uint16_t xi, int lt) {
    return padc_l_blocked(&g_l_blocked, xi, (uint8_t)(lt < 0 ? 0 : lt > 255 ? 255 : lt));
}
static int g_r_blocked;
int hostopt_r_blocked(uint16_t xi) {
    if (xi & PADC_XI_BACK) g_r_blocked = 1;
    else if (!(xi & PADC_XI_RB)) g_r_blocked = 0;
    return g_r_blocked;
}
/* LB as the game's own button (gamedesc.h pad_lb_game) */
static volatile int g_lb_game;
int hostopt_lb_game_held(void) { return g_lb_game; }

/* LB / RB where the game gives them something else for now (gamedesc.h
 * pad_shoulder: D2's fights and lists).  What a press means is chosen as the
 * button goes down; where that changes under a held button it gives nothing,
 * not even its mapping or the game's own LB, until it is let go.  Returns 1
 * when the button is taken (*dcb: what it gives, DCB_NONE while quiet). */
static struct { int down, quiet, want; } g_shoulder[2];
static int shoulder_taken(int xb, int down, int *dcb) {
    int k = xb == XB_RB;
    *dcb = DCB_NONE;
    if (!down) {
        g_shoulder[k].down = g_shoulder[k].quiet = 0;
        return 0;
    }
    int want = game_pad_shoulder(xb);
    if (!g_shoulder[k].down) {
        g_shoulder[k].down = 1;
        g_shoulder[k].want = want;
    } else if (want != g_shoulder[k].want) {
        g_shoulder[k].quiet = 1;
    }
    if (g_shoulder[k].quiet) return 1;
    if (want < 0) return 0;
    *dcb = want;
    return 1;
}

/* Buttons (the D-pad included) and triggers held while a menu is open, and
 * as it closes (the A that pressed Close, the B or Back that closed it), reach
 * the game only after release.  Latched at every poll while a menu is open
 * and, because the Settings screen pauses the emulation (no poll at all while
 * it is up), also at the moment it closes (hostopt_menu_closed, called by the
 * overlay with the pad as it is then).  Nothing is latched while no menu has
 * been open, so the pad data is unchanged. */
static uint16_t g_menu_held;
static uint8_t g_menu_trig;   /* bit 0 LT, bit 1 RT */

static uint8_t trig_bits(int lt, int rt) {
    return (uint8_t)((lt > PADC_TRIG_OTHER ? 1 : 0) | (rt > PADC_TRIG_OTHER ? 2 : 0));
}

/* R3's re-centre (hostopt.h): the game gets the L of a short L press.  It
 * goes in after hostopt_map_buttons, so it is never a second L on top of a
 * withheld one: with Back held (g_l_blocked) or a menu open it is dropped
 * for good, as the pad's own L would be.  The clock going back (a state
 * load) ends it too; n = 0 cancels. */
static uint64_t g_rc_from, g_rc_until;
void hostopt_recentre_pulse(uint64_t v, unsigned n) {
    g_rc_from = v;
    g_rc_until = n ? v + n : 0;
}
int hostopt_recentre_inject(uint64_t v) {
    if (!g_rc_until) return 0;
    if (v < g_rc_from || v >= g_rc_until || g_hostopt_capture || g_l_blocked) {
        g_rc_until = 0;
        return 0;
    }
    return 1;
}

void hostopt_menu_closed(uint16_t xi, int lt, int rt) {
    g_menu_held |= xi;
    g_menu_trig |= trig_bits(lt, rt);
}

static const uint32_t bits[DCB_COUNT] = {0, DC_A, DC_B, DC_X, DC_Y, DC_START, DC_UP, DC_DOWN, DC_LEFT, DC_RIGHT,
                                         0, 0, DC_C, DC_Z, DC_D};

uint32_t hostopt_map_buttons(uint16_t xi, int *lt, int *rt) {
    static const struct { uint16_t xi; uint32_t dc; } dpad[4] = {
        {0x0001, DC_UP}, {0x0002, DC_DOWN}, {0x0004, DC_LEFT}, {0x0008, DC_RIGHT}};   /* XINPUT_GAMEPAD_DPAD_* */
    uint32_t pressed = 0;
    uint8_t trig = trig_bits(*lt, *rt);
    int lblock = hostopt_l_blocked(xi, *lt);
    int rblock = hostopt_r_blocked(xi);
    int lbgame = game_pad_lb_game();
    if (lblock) *lt = 0;
    if (g_hostopt_capture) {
        g_menu_held = xi;
        g_menu_trig = trig;
    } else {
        g_menu_held &= xi;
        g_menu_trig &= trig;
    }
    if (g_menu_trig & 1) *lt = 0;
    if (g_menu_trig & 2) *rt = 0;
    for (int i = 0; i < 4; i++)
        if ((xi & dpad[i].xi) && !(g_menu_held & dpad[i].xi)) pressed |= dpad[i].dc;
    g_lb_game = 0;
    int step[2], taken[2];
    taken[0] = shoulder_taken(XB_LB, (xi & PADC_XI_LB) != 0, &step[0]);
    taken[1] = shoulder_taken(XB_RB, (xi & PADC_XI_RB) != 0, &step[1]);
    for (int i = 0; i < XB_COUNT; i++) {
        if (!(xi & k_xi_bits[i])) continue;
        if (i == XB_LB && lblock) continue;
        if (i == XB_RB && rblock) continue;
        if (g_menu_held & k_xi_bits[i]) continue;
        if ((i == XB_LB && taken[0]) || (i == XB_RB && taken[1])) {
            int s = step[i == XB_RB];
            if (s == DCB_LTRIG) *lt = 255;   /* a trigger (D2: the scope's zoom) */
            else if (s == DCB_RTRIG) *rt = 255;
            else pressed |= bits[s];
            continue;
        }
        if (i == XB_LB && lbgame) {   /* the game's own LB: not its remapping */
            g_lb_game = 1;
            continue;
        }
        int t = g_hostopt.map[i];
        if (t <= DCB_NONE || t >= DCB_COUNT) continue;
        if (t == DCB_LTRIG) *lt = 255;
        else if (t == DCB_RTRIG) *rt = 255;
        else pressed |= bits[t];
    }
    return pressed;
}

uint32_t hostopt_map_script_shoulders(uint16_t xi, int *lt, int *rt) {
    uint32_t pressed = 0;
    int lblock = hostopt_l_blocked(xi, *lt);
    int rblock = hostopt_r_blocked(xi);
    if (lblock) *lt = 0;
    g_lb_game = 0;
    static const int sh[2] = {XB_LB, XB_RB};
    for (int k = 0; k < 2; k++) {
        int i = sh[k], step, taken = shoulder_taken(i, (xi & k_xi_bits[i]) != 0, &step);
        if (!(xi & k_xi_bits[i]) || (i == XB_LB && lblock) || (i == XB_RB && rblock)) continue;
        if (taken) {
            if (step == DCB_LTRIG) *lt = 255;
            else if (step == DCB_RTRIG) *rt = 255;
            else pressed |= bits[step];
            continue;
        }
        if (i == XB_LB && game_pad_lb_game()) {
            g_lb_game = 1;
            continue;
        }
        int t = g_hostopt.map[i];
        if (t <= DCB_NONE || t >= DCB_COUNT) continue;
        if (t == DCB_LTRIG) *lt = 255;
        else if (t == DCB_RTRIG) *rt = 255;
        else pressed |= bits[t];
    }
    return pressed;
}

/* First-person look inversion.  The R trigger puts Illbleed in its
 * first-person view: camera mode byte 0x8C1A397A becomes 4 (a mode the game
 * forces; the D-pad cannot select it) and the player state 0x8C168220 becomes
 * 7; the analog stick (PDS_PERIPHERAL x1/y1) then turns and tilts the view.
 * The stick bytes the game reads are flipped here only while mode 4 is on and
 * the player is in control, so the guest sees ordinary pad data and nothing
 * changes when the options are off. */
#define CAM_MODE_1P   4
#define CAM_MODE_ADDR 0x8C1A397Au

static uint8_t flip_axis(uint8_t v) { return v == 0 ? 0xFF : (uint8_t)(256 - v); }   /* mirror about 0x80 */

void hostopt_stick_filter(sh4_ctx *c, uint8_t *joyx, uint8_t *joyy) {
    if (!g_hostopt.cam1p_invert_x && !g_hostopt.cam1p_invert_y) return;
    if (!c || c->ram[SH4_RAM_OFF(CAM_MODE_ADDR)] != CAM_MODE_1P) return;
    if (!cheats_player_free(c)) return;
    if (g_hostopt.cam1p_invert_x) *joyx = flip_axis(*joyx);
    if (g_hostopt.cam1p_invert_y) *joyy = flip_axis(*joyy);
}
