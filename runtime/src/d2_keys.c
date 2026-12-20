/* D2's keyboard and mouse layout (kbm.h kbm_game): its default bindings, the
 * names Settings shows for the actions, and what the keys give in a fight, in
 * the item and weapon menus and on the snowmobile (findings skill d2.md,
 * "Fight controls, the quick lists, the snowmobile's controls").
 *
 * The plain layout is the pad: E / Enter / left click A, Q / Backspace B,
 * Space X, Tab / M Y, F / middle click L, R / right click / V R, WASD the
 * stick.  On top of it:
 *  - a menu (item list: Q+4 == 2, weapon list: 4; mask 0x100), in a fight, on
 *    foot or in the cabin: the wheel steps (the D-pad's Left / Right: a notch
 *    up the previous entry, down the next), A / D step as the stick (one step
 *    a push), right click closes it (B).
 *  - a fight (mask 0x01) without a menu: a notch up, or A, turns to the next
 *    target on the left (X), a notch down, or D, on the right (B); one press,
 *    one turn.  The arrow keys are the stick there (the sight); W and S
 *    nothing (the game turns only left and right).
 *  - riding (mask 0x08 without 0x01: a fight on the snowmobile takes the
 *    fight's controls): W / left click the throttle (R), S / right click the
 *    brake (L), A / D steer; W and S are not the stick there (up only makes
 *    a harder start and turns her off her line).
 *  - through the rifle's scope: W / S zoom in / out (R / L), the wheel too
 *    (d2_game.c takes its notches), A / D and the arrow keys turn the view as
 *    the stick; fire and the rest as on foot.
 * The mouse in a fight's aim, in the scope and in first person is d2_game.c's. */
#include "kbm.h"
#include "sh4.h"
#include "sh4rt.h"

#include <string.h>

#define K2 KBM_PACK2
#define K3 KBM_PACK3
#define COUNT(a) ((int)(sizeof(a) / sizeof(a)[0]))

/* until 0.6.1: the shared defaults (STILLBLEED's: R key and middle click L) */
static const int k_old[KA_COUNT] = KBM_DEFAULTS_INIT;
static const int k_new[KA_COUNT] = {
    [KA_FORWARD] = 'W', [KA_BACK] = 'S', [KA_LEFT] = 'A', [KA_RIGHT] = 'D', [KA_WALK] = 0xA0,
    [KA_ACTION] = K2('E', 0x0D), [KA_CANCEL] = K2('Q', 0x08), [KA_ATTACK] = 0x20, [KA_CONTEXT] = KBM_VK_LBUTTON,
    [KA_MAP] = K2(0x09, 'M'), [KA_START] = K2(0x1B, 'P'),
    [KA_RECENTRE] = K2('F', KBM_VK_MBUTTON), [KA_FIRST] = K3('R', KBM_VK_RBUTTON, 'V'),
    [KA_DUP] = 0x26, [KA_DDOWN] = 0x28, [KA_DLEFT] = 0x25, [KA_DRIGHT] = 0x27};

static const char *const k_labels[KA_COUNT] = {
    [KA_FORWARD] = "Move forward / throttle / scope zoom in",
    [KA_BACK] = "Move back / brake / scope zoom out",
    [KA_LEFT] = "Move left; fight: next target left", [KA_RIGHT] = "Move right; fight: next target right", [KA_WALK] = "Walk (hold)",
    [KA_ACTION] = "Examine / confirm, fire, get on/off (A)",
    [KA_CANCEL] = "Back, next target right (B)",
    [KA_ATTACK] = "Next target left (X)",
    [KA_CONTEXT] = "Examine / confirm, fire; snowmobile: throttle",
    [KA_MAP] = "First-person look (Y)",
    [KA_START] = "Status screen (Start)",
    [KA_RECENTRE] = "Items / brake / zoom out (L)",
    [KA_FIRST] = "Weapons / throttle / zoom in (R)",
    [KA_DUP] = "D-pad up; fight: aim up", [KA_DDOWN] = "D-pad down; fight: aim down",
    [KA_DLEFT] = "D-pad left; fight: aim left", [KA_DRIGHT] = "D-pad right; fight: aim right"};

static const kbm_rule k_menu_rules[] = {
    {KA_FIRST, KBM_VK_RBUTTON, KO_B, 0},
};
static const kbm_rule k_fight_rules[] = {
    {KA_LEFT, 0, KO_X, 0},
    {KA_RIGHT, 0, KO_B, 0},
    {KA_FORWARD, 0, KO_NONE, 0},
    {KA_BACK, 0, KO_NONE, 0},
    {KA_DUP, 0, KO_SUP, 0},
    {KA_DDOWN, 0, KO_SDOWN, 0},
    {KA_DLEFT, 0, KO_SLEFT, 0},
    {KA_DRIGHT, 0, KO_SRIGHT, 0},
};
static const kbm_rule k_ride_rules[] = {
    {KA_FORWARD, 0, KO_RT, 1},
    {KA_BACK, 0, KO_LT, 1},
    {KA_CONTEXT, 0, KO_RT, 0},
    {KA_FIRST, KBM_VK_RBUTTON, KO_LT, 0},
};
static const kbm_rule k_scope_rules[] = {
    {KA_FORWARD, 0, KO_RT, 0},
    {KA_BACK, 0, KO_LT, 0},
    {KA_DUP, 0, KO_SUP, 0},
    {KA_DDOWN, 0, KO_SDOWN, 0},
    {KA_DLEFT, 0, KO_SLEFT, 0},
    {KA_DRIGHT, 0, KO_SRIGHT, 0},
};
static const kbm_layout k_scope = {.name = "scope", .rules = k_scope_rules, .nrules = COUNT(k_scope_rules), .wheel_game = 1};
static const kbm_layout k_menu = {"menu", k_menu_rules, COUNT(k_menu_rules), KO_DLEFT, KO_DRIGHT};
static const kbm_layout k_fight = {"fight", k_fight_rules, COUNT(k_fight_rules), KO_X, KO_B};
static const kbm_layout k_ride = {"snowmobile", k_ride_rules, COUNT(k_ride_rules), KO_NONE, KO_NONE};

#define D2_MODE_PTR   0x8C2D1244u   /* -> the mode mask (0x8C688E40) */
#define D2_MENU_STATE 0x8C3C80C4u   /* 2 the item list, 4 the weapon list */
#define D2_MENU_SLIDE 0x8C3C81B0u   /* game frames left of the list's slide to the entry stepped to */
#define M_FIGHT  0x01u
#define M_RIDE   0x08u
#define M_SCENE  0x20u
#define M_MENU   0x100u
#define M_EXP    0x800000u          /* the experience screen after a fight (0x80200A riding): A goes on */

static uint32_t rd(const uint8_t *ram, uint32_t a) {
    uint32_t v;
    if (a < 0x8C000000u || a > 0x8D000000u - 4u) return 0;
    memcpy(&v, ram + SH4_RAM_OFF(a), 4);
    return v;
}

int d2_scope_live(void);   /* d2_game.c: the view is through the rifle's scope */
static const kbm_layout *layout_now(const uint8_t *ram) {
    uint32_t m = rd(ram, rd(ram, D2_MODE_PTR)), q = rd(ram, D2_MENU_STATE);
    if (m & M_SCENE) return NULL;
    if ((m & M_MENU) && (q == 2u || q == 4u)) return &k_menu;
    if (m & M_FIGHT) return &k_fight;
    if (d2_scope_live()) return &k_scope;
    if ((m & (M_RIDE | M_MENU | M_EXP)) == M_RIDE) return &k_ride;
    return NULL;
}

/* what the pad's shoulder buttons step now (d2_game.c d2_pad_shoulder): 1 an
 * item or weapon list, 2 a fight's targets, 0 neither */
int d2_pad_steps(const uint8_t *ram) {
    const kbm_layout *l = layout_now(ram);
    return l == &k_menu ? 1 : l == &k_fight ? 2 : 0;
}

/* a list takes the next step once it has slid to the last one (8 game frames) */
static int wheel_ready(const uint8_t *ram, const kbm_layout *lay) { return lay != &k_menu || rd(ram, D2_MENU_SLIDE) == 0; }

const kbm_game d2_kbm = {k_new, k_old, k_labels, 3, layout_now, wheel_ready};
