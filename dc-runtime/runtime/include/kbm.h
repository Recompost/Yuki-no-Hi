/* Keyboard and mouse (kbm_core.c: bindings, mapping and mouse maths, no host
 * dependencies; kbm.c: Win32 Raw Input mouse, cursor capture, key polling).
 *
 * Bindings: each action (a Dreamcast control, by what it does in Illbleed)
 * has up to KBM_SLOTS keys or mouse buttons, packed 8 bits each into one int
 * (Windows virtual-key codes; 0 = empty slot).  illbleed.ini keys
 * key_<action> = <name>[, <name>...] (settings.c), e.g. key_cancel = Q, Backspace.
 *
 * Movement keys give the analog stick at full tilt (a diagonal normalised to
 * the same length); the walk key, held, scales it to KBM_WALK_TILT, below the
 * game's run threshold (magnitude 125 of ~127.5), so it stays a walk even
 * with run_full_tilt.  Mouse movement (Raw Input, no acceleration) turns the
 * right-stick camera (third person, freecam.c) or the first-person free look
 * (freecam.c, cam1p_freelook) by mouse_sens * KBM_DEG_PER_COUNT degrees per
 * count.
 */
#ifndef KBM_H
#define KBM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    KA_FORWARD, KA_BACK, KA_LEFT, KA_RIGHT, KA_WALK,
    KA_ACTION,      /* Dreamcast A: examine / take / talk / confirm; in the monitor view: search */
    KA_CANCEL,      /* B: cancel / back / close a menu */
    KA_ATTACK,      /* X: jump while exploring, attack in a fight */
    KA_CONTEXT,     /* A when exploring, X in a fight (kbm_combat_from; chosen at the press) */
    KA_MAP,         /* Y: the map */
    KA_START,       /* Start: VISITOR STATUS (pause, items) */
    KA_RECENTRE,    /* L trigger: re-centre the camera */
    KA_FIRST,       /* R trigger: first-person view (then A: the Horror Monitor) */
    KA_DUP, KA_DDOWN, KA_DLEFT, KA_DRIGHT,   /* D-pad: menus; up/down change the camera mode */
    KA_COUNT
};
#define KBM_SLOTS 3
#define KBM_WALK_TILT 0.6f            /* stick length while the walk key is held (game: run above ~0.98) */
#define KBM_DEG_PER_COUNT 0.0022f     /* degrees per mouse count at sensitivity 1 (default 40: 0.088) */

/* special codes beyond the virtual keys: none (the mouse wheel is not
 * bindable; it zooms the map, kbm_wheel_take) */
#define KBM_VK_LBUTTON 0x01
#define KBM_VK_RBUTTON 0x02
#define KBM_VK_MBUTTON 0x04
#define KBM_VK_XBUTTON1 0x05
#define KBM_VK_XBUTTON2 0x06
int kbm_is_mouse_button(int vk);

extern const char *const kbm_action_keys[KA_COUNT];    /* ini names: "forward", "attack", ... */
extern const char *const kbm_action_labels[KA_COUNT];  /* Settings screen labels */
extern const int kbm_default_bind[KA_COUNT];           /* packed */
/* the defaults as an initialiser (also for g_hostopt's static defaults):
 * W S A D, LShift walk; E / Enter action (examine, A); Q / Backspace
 * cancel; Space jump / attack (X: Illbleed's X jumps while exploring and
 * attacks in a fight; up to v0.7.31 F was X and Space was A; F is now
 * unbound); Mouse1 context
 * (action exploring, attack in a fight; v0.7.15, before: Mouse1 attack);
 * Tab / M map; Esc / P start (Esc is taken by the quick menu first, overlay.cpp, so P
 * is the one that reaches the game); R / Mouse3 re-centre; Mouse2 / V first person;
 * arrow keys D-pad */
#define KBM_PACK2(a, b) ((a) | (b) << 8)
#define KBM_PACK3(a, b, c) ((a) | (b) << 8 | (c) << 16)
#define KBM_DEFAULTS_INIT                                                                                    \
    {'W', 'S', 'A', 'D', 0xA0, KBM_PACK2('E', 0x0D), KBM_PACK2('Q', 0x08), 0x20, 0x01,                        \
     KBM_PACK2(0x09, 'M'), KBM_PACK2(0x1B, 'P'), KBM_PACK2('R', 0x04), KBM_PACK2(0x02, 'V'), 0x26, 0x28, 0x25, \
     0x27}
/* the attack binding up to v0.7.14 (Mouse1, F): an illbleed.ini without a
 * key_context line and with this attack moves Mouse1 to context (settings.c) */
#define KBM_OLD_ATTACK_DEFAULT KBM_PACK2(0x01, 'F')
/* the action and attack defaults from v0.7.15 to v0.7.31 (E, Space, Enter;
 * F): an illbleed.ini from those builds (no key_layout line) is read with
 * these as its defaults, then kbm_migrate_space */
#define KBM_V0731_ACTION_DEFAULT KBM_PACK3('E', 0x20, 0x0D)
#define KBM_V0731_ATTACK_DEFAULT 'F'
/* key_layout in illbleed.ini: 2 = this layout (written by every save; an ini
 * with it is never migrated again, so a player who binds the old layout back
 * keeps it); a game with its own keys (kbm_game below) writes its own number */
#define KBM_LAYOUT_SPACE 2

/* names: "W", "Space", "LShift", "Mouse1", ... ; parse returns the code, 0
 * for "none"/"", -1 if unknown */
const char *kbm_key_name(int vk, char *buf, size_t cap);
int kbm_key_parse(const char *name);
/* reserved by the runtime (F1 Settings, F5/F9 save states, F12 bug report) */
int kbm_key_reserved(int vk);

/* packed bindings */
int kbm_bind_get(int packed, int slot);
int kbm_bind_set(int packed, int slot, int vk);
int kbm_bind_has(int packed, int vk);
int kbm_bind_remove(int packed, int vk);   /* also compacts the slots */
/* "W, Up" <-> packed; parse returns 1 on success (unknown names fail) */
int kbm_bind_parse(const char *text, int *packed);
void kbm_bind_format(int packed, char *out, size_t cap);
/* the v0.7.15 migration (settings.c, after reading an ini): an ini from an
 * older build has no key_context line; if its attack binding is still the old
 * default (Mouse1, F), Mouse1 moves to the context action.  Any other attack
 * binding (the player's own) is kept as it is, and a context default bound
 * to another action in the file is dropped from context (no key bound
 * twice).  Returns 1 if it changed kb. */
int kbm_migrate_context(int kb[KA_COUNT], int had_context_line);
/* the Space layout migration (settings.c, after kbm_migrate_context, for an
 * ini without key_layout; a missing key_action / key_attack line counts as
 * the v0.7.31 default).  The rule: a player never loses a working key and no
 * key ends up bound twice by the migration.
 *  - action and attack both the v0.7.31 defaults (E, Space, Enter; F), with
 *    Space bound to no other action: the new defaults (E, Enter; Space).
 *    Space moves from action to attack, F is left unbound (both actions keep
 *    working keys).  Returns KBM_MIGRATED_SWAP.
 *  - attack still F, action the player's own: Space is added in front of F
 *    (attack = Space, F) when Space is bound to no action at all; F is kept
 *    (nothing is taken away from a half-custom layout).  Returns
 *    KBM_MIGRATED_ADDED.  If Space is bound anywhere: unchanged.
 *  - action still the old default, attack the player's own: unchanged.
 *    Moving Space to attack would take a key from action and either bind it
 *    twice or replace the player's own attack keys.
 *  - anything else: unchanged.  Returns 0 when nothing changed. */
enum { KBM_MIGRATED_SWAP = 1, KBM_MIGRATED_ADDED = 2 };
int kbm_migrate_space(int kb[KA_COUNT]);

/* the pad the keys give */
typedef struct {
    uint32_t buttons;        /* Dreamcast bits as in maple_input.c (1 = pressed) */
    int lt, rt;              /* 0 or 255 */
    float sx, sy;            /* stick -1..1 (sy: -1 = forward/up) */
    int stick;               /* a movement key is down */
    int any;                 /* any bound key is down */
} kbm_pad;
typedef int (*kbm_down_fn)(void *user, int vk);
/* combat: what the context binding (KA_CONTEXT) gives, X (1) or A (0); the
 * caller decides it when that binding goes down and keeps it while held
 * (kbm_context_latch) */
void kbm_map(const int bind[KA_COUNT], kbm_down_fn down, void *user, int combat, kbm_pad *out);
int kbm_action_held(const int bind[KA_COUNT], int action, kbm_down_fn down, void *user);
/* ---- a game's own key layout (gamedesc.h game_desc_ops.kbm) ----
 * A game may give the keys its own defaults and Settings labels, and change
 * what some of them do while the game is in a certain place (D2: the combat
 * menus, the snowmobile).  NULL: STILLBLEED's (kbm_default_bind,
 * kbm_action_labels, kbm_map with the context binding's fight rule).
 *
 * A layout is a list of rules over the bindings' plain meaning (each action
 * its Dreamcast control; the context binding A): "this action (or only this
 * key of it) gives that instead".  The rules go by action, so a player's own
 * bindings follow them; a rule with a vk applies only while that key is
 * bound to the action (a mouse button's part on its default action; moved
 * elsewhere it is simply that action).  The mouse wheel has no binding: a
 * layout names what a notch gives, one press and release for each, so a
 * game that takes one step per push takes one per notch. */
enum {
    KO_NONE, KO_A, KO_B, KO_X, KO_Y, KO_START, KO_DUP, KO_DDOWN, KO_DLEFT, KO_DRIGHT, KO_LT, KO_RT,
    KO_SUP, KO_SDOWN, KO_SLEFT, KO_SRIGHT   /* the stick, pushed that way */
};
typedef struct {
    uint8_t action;       /* KA_* */
    uint8_t vk;           /* 0: every key of the action, else only this one */
    uint8_t out;          /* KO_* */
    uint8_t live;         /* a key already down as the layout comes up takes this at once (a held
                           * movement key becomes the throttle); 0: it gives nothing until pressed again */
} kbm_rule;
typedef struct {
    const char *name;     /* the log */
    const kbm_rule *rules;
    int nrules;
    uint8_t wheel_up, wheel_down;   /* KO_* a notch presses (KO_NONE: the wheel does nothing) */
    uint8_t wheel_game;             /* 1: the notches are left for the game's code (kbm_wheel_take) */
} kbm_layout;
typedef struct {
    const int *defaults;                 /* KA_COUNT packed bindings */
    const int *old_defaults;             /* those of builds before layout_version (kbm_migrate_defaults) */
    const char *const *labels;           /* KA_COUNT Settings labels */
    int layout_version;                  /* key_layout in the ini: > KBM_LAYOUT_SPACE, at most KBM_LAYOUT_MAX */
    /* the layout now from guest RAM (NULL: the bindings' plain meaning); called every poll */
    const kbm_layout *(*layout)(const uint8_t *ram);
    /* 1 while the game takes a notch's press there (D2's menus ignore presses
     * while the list slides to the next entry): the next notch waits for it;
     * NULL: always */
    int (*wheel_ready)(const uint8_t *ram, const kbm_layout *lay);
} kbm_game;
#define KBM_LAYOUT_MAX 3
#define KBM_WHEEL_PRESS 4u   /* vblanks a notch's press is held (a game at 30 or 20 frames a second sees it) ... */
#define KBM_WHEEL_GAP   4u   /* ... and is up before the next */
#define KBM_WHEEL_QUEUE 4    /* notches kept waiting: a spin of the wheel does not run on for long */
/* What a key gives is chosen as it goes down and kept until it is let go
 * (as the context binding's): where the layout changes under a held key so
 * that it would give something else, it gives nothing until released (the
 * right click that closes a menu must not open the next one; the click that
 * gets on must not be the throttle), unless the new rule is live. */
typedef struct {
    const kbm_layout *lay;               /* at the last poll */
    uint8_t st[KA_COUNT][KBM_SLOTS];     /* 0 up, 1 down and giving out, 2 down and quiet */
    uint8_t out[KA_COUNT][KBM_SLOTS];
    float wheel;                         /* part of a notch (high-resolution wheels) */
    int queue;                           /* notches to press, up positive */
    uint8_t wheel_out;                   /* the notch being pressed (KO_*) */
    uint64_t wheel_off, wheel_next;      /* its release, the earliest next press (vblanks) */
} kbm_layout_state;
/* one poll: notches = the wheel since the last one, ready = the game takes
 * another notch now (kbm_game wheel_ready), now = the vblank count;
 * returns 1 when the layout changed since the last poll */
int kbm_map_layout(const int bind[KA_COUNT], const kbm_layout *lay, kbm_layout_state *st, kbm_down_fn down, void *user,
                   float notches, int ready, uint64_t now, kbm_pad *out);
/* an ini from before the game's layout_version (settings.c).  had[a]: the
 * file has that action's line; a missing one meant the old default.  The
 * actions whose defaults changed move to the new ones together, when every
 * one of them still holds its old default; a new key the player has bound
 * to another action is left there (no key bound twice).  Anything the player
 * changed: unchanged.  Returns 1 when it moved them. */
int kbm_migrate_defaults(int kb[KA_COUNT], const uint8_t had[KA_COUNT], const int oldd[KA_COUNT], const int newd[KA_COUNT]);

/* The title screen's Start (1.0).  Illbleed's PRESS START BUTTON takes
 * only the Dreamcast's Start (P by default; Esc opens the quick menu), which nobody guesses on a
 * PC.  There, and only there (title: titlereset.h TITLE_PRESS_START, from the
 * game's mode and title phase), every key or mouse button that gives the
 * Dreamcast A outside a fight also presses Start: the keys bound to Action
 * (E, Enter by default) and to the context binding (Mouse1 by default).  So
 * a player who rebinds keeps the rule on their own confirm keys, and a key
 * moved to another action (Mouse1 rebound to Cancel, say) loses it.  The
 * title menu (NEW GAME / LOAD GAME / OPTIONS) and everything after it take
 * A already (findings), so nothing changes anywhere else: in play Enter is
 * A only.  Returns the Dreamcast Start bit or 0. */
uint32_t kbm_title_start(const int bind[KA_COUNT], kbm_down_fn down, void *user, int title);
/* The rule applied to one poll's buttons (kbm_map's output): a confirm key
 * pressed (or still held) on PRESS START BUTTON latches; while latched its
 * press is Start there and never A, also after the game has moved on to the
 * title menu, until every confirm key is let go.  Without that, the A of an
 * Enter held a few frames reached the menu that came up and picked NEW GAME
 * (the menu takes the A still held as it opens).  *latch: the state (0 at
 * start); returns 1 while latched. */
int kbm_title_apply(const int bind[KA_COUNT], kbm_down_fn down, void *user, int title, int *latch, uint32_t *buttons);
/* Illbleed's game mode word (0x8C1A41C4) and event lock (0x8C1A41E8) -> 1 in
 * a fight: mode 5 with the lock 0.  Mode 0 is exploring, 12 an encounter
 * about to start or just over, 13 its first frame, 5 the fight (regular
 * enemies, bosses, HB02B's chaser), 6 the fight won, 14 the player dying
 * (findings skill illbleed.md, "In combat: the game mode word").  Anything
 * else (a value not seen, an event scene) is 0: the context binding is then
 * Action. */
#define KBM_GAME_MODE  0x8C1A41C4u
#define KBM_EVENT_LOCK 0x8C1A41E8u
int kbm_combat_from(uint32_t mode, uint32_t lock);
/* the context binding's choice, latched at its press: held = the binding is
 * down now; *latch is the state (-1 = not held); returns the combat value to
 * pass to kbm_map */
int kbm_context_latch(int *latch, int held, int combat_now);

/* The cursor capture, decided once per vblank (kbm.c kbm_vblank).  engaged:
 * the player clicked to capture (and has not pressed Esc or lost the focus);
 * foreground: the game window has the focus; menu_open: the Settings screen
 * or the developer menu is up (g_hostopt_capture); event_lock: the game's
 * word at KBM_EVENT_LOCK.
 *   KBM_CAP_OFF   the cursor is shown and free (not engaged, another window,
 *                 our own menu)
 *   KBM_CAP_HOLD  captured (hidden, clipped) but the movement does not turn
 *                 the view: the game's own pause screens (lock KBM_LOCK_PAUSE:
 *                 the map, VISITOR STATUS and its pages).  On the map the
 *                 movement pans it (kbm_map_pan_take, mapzoom.c mappan_poll);
 *                 elsewhere it is dropped.  The mouse buttons follow
 *                 kbm_pause_mouse there, not their bindings; the wheel zooms
 *                 the map as always.  Up to v0.7.23 these released the cursor.
 *   KBM_CAP_LOOK  captured, the movement turns the view */
#define KBM_LOCK_PAUSE 3u
#define KBM_PAUSE_SCREEN 0x8C1A41ECu   /* the pause screen while the lock is 3 (mapzoom.h MZ_SCREEN) */
enum { KBM_CAP_OFF, KBM_CAP_HOLD, KBM_CAP_LOOK };
int kbm_capture_mode(int engaged, int foreground, int menu_open, uint32_t event_lock);

/* Auto-capture in fullscreen (v0.7.32; borderless or exclusive): the
 * keyboard or a real mouse movement over the window engages the capture, as
 * a click does in a window.  kbm_auto_engage decides it, once per vblank,
 * for the input seen since the last one (KBM_IN_* bits): 1 only in
 * fullscreen, with the game window in the foreground, no menu of ours up
 * (Settings, the developer menu, the start screen and the first-launch
 * question all set menu_open: g_hostopt_capture) and not on the game's
 * pause screens (event lock KBM_LOCK_PAUSE: VISITOR STATUS, the map).  A
 * windowed game never auto-captures (a click does); a pad never counts, so a
 * pad-only player is never captured. */
enum { KBM_IN_KEY = 1, KBM_IN_MOUSE_MOVE = 2 };
int kbm_auto_engage(int fullscreen, int foreground, int menu_open, uint32_t event_lock, int input);
/* a key press that is game input for the auto-capture: bound to an action
 * in bind, not a mouse button, not reserved (F1, F5, F9, F12), not Alt or
 * Win, and not pressed with Win held (Win+... are Windows' own; Alt+...
 * arrive as WM_SYSKEYDOWN, never here) */
int kbm_key_is_game_input(const int bind[KA_COUNT], int vk, int win_held);
/* a WM_MOUSEMOVE that really moved the pointer (overlay.cpp pointer_moved's
 * filter): Windows also sends one at the same position (a clip, a cursor
 * change, the window placed under the pointer).  The first position after
 * a reset (have = 0) only sets the baseline. */
typedef struct { int have; long x, y; } kbm_ptr;
int kbm_pointer_moved(kbm_ptr *p, long x, long y);

/* One key's state for the game, through its "kept up until released" flag
 * (suppress[vk & 0xFF]): `down` is the physical state.  `refocus` is set for
 * the first poll after the focus came back: a key already down then was
 * pressed for another window or for Windows' own chords (Alt+Tab), so it is
 * kept up until released.  Checked as each key is asked, with the poll's own
 * GetAsyncKeyState read: no sweep of all 249 keys on the emulation thread
 * at the moment the window manager is busiest (focus-back stalls, v0.7.25). */
int kbm_key_gate(uint8_t suppress[256], int vk, int down, int refocus);

/* The mouse buttons on the game's pause screens (lock KBM_LOCK_PAUSE), as on
 * a PC map or menu: the right button is Back (Dreamcast B: closes the map,
 * leaves VISITOR STATUS or one of its pages), the others do nothing.  Up to
 * v0.7.24 they acted as their bindings there (Mouse1 = action closed the map,
 * Mouse2 = first person = R zoomed it).  A button down on a pause screen stays
 * off for its binding until it is released, so the click that closes the map
 * does not reach play (Mouse2 is first person there).  Back is given for a
 * press made on a pause screen (not for one already held as it opened) and
 * only while the pause screen is up.  The keys and the pad are unchanged.
 * kbm_pause_mouse_step once per poll (pause: lock == 3), then the bindings
 * read through kbm_pause_down (user = a kbm_pause_wrap). */
typedef struct {
    uint8_t supp[8];   /* per mouse button (vk 1..6): kept from its binding until released */
    int back;          /* the right button pressed on a pause screen, still held */
    int rprev;         /* the right button at the last step */
} kbm_pause_mouse;
typedef struct { kbm_pause_mouse *m; kbm_down_fn down; void *user; } kbm_pause_wrap;
/* returns the Dreamcast B bit while Back is held (0 otherwise) */
uint32_t kbm_pause_mouse_step(kbm_pause_mouse *m, int pause, kbm_down_fn down, void *user);
int kbm_pause_down(void *wrap, int vk);

/* mouse counts -> view turn in radians: right = turn right, up = look up
 * (screen y grows downwards; invert_y flips) */
void kbm_mouse_angles(double dx, double dy, int sens, int invert_y, float *right, float *up);

/* ---- kbm.c (host) ---- */
/* the keys and mouse for the game this poll (maple_input.c); zero when the
 * window is not focused */
void kbm_poll(kbm_pad *out);
int kbm_key_held(int vk);   /* a key down now, with the focus (Windows virtual-key code) */
/* at start-up (pvr_display.c, as the window is made): the console's window,
 * asked once, so no pad poll waits for the console host */
void kbm_console_window_init(void);
/* the same mapping for an input script's virtual keys (tests) */
void kbm_map_virtual(const uint8_t *keys, int nkeys, kbm_pad *out);
/* once per vblank (overlay_vblank, before freecam_vblank): capture state,
 * the mouse movement of this vblank (raw input + script) */
void kbm_vblank(void *sh4ctx, void *hwnd);
/* this vblank's mouse movement in counts (0 when not captured, and on the
 * map: that movement pans the map instead) */
void kbm_mouse_delta(float *dx, float *dy);
/* the mouse movement on the map (lock 3, screen 6 or 5; captured, or an
 * input script's mouse=) since the last call, in counts; dropped every
 * vblank the map is not up, so none is saved up for later (mapzoom.c) */
void kbm_map_pan_take(float *dx, float *dy);
/* the right button's Back on a pause screen is held (kbm_pause_mouse; the
 * real mouse or a script's keys=Mouse2) */
int kbm_back_click(void);
/* mouse wheel notches since the last call (positive: away from the player),
 * from WM_MOUSEWHEEL with the window focused and Settings closed, plus an
 * input script's wheel=; taken by the map zoom (mapzoom.c), its only use */
float kbm_wheel_take(void);
/* the recentre binding is held (freecam.c: as LT) */
int kbm_recentre_held(void);
/* a key the window used itself (Alt+Enter): not down for the bindings until
 * it is released (Windows) */
void kbm_suppress_key(int vk);
/* a menu just closed: every key down now is ignored until released (also
 * done at the next kbm_vblank; this covers a game poll before it) */
void kbm_menu_closed(void);
/* Esc in a window: the mouse capture let go (the overlay's Esc that opens
 * the quick menu never reaches kbm_wndproc) */
void kbm_esc_release(void);
/* pvr_display.c wndproc (after the overlay): 1 when consumed */
int kbm_wndproc(void *hwnd, unsigned msg, uintptr_t wp, intptr_t lp);
/* status for the Settings screen */
typedef struct { int captured, engaged, used; float last_dx, last_dy; } kbm_status;
void kbm_get_status(kbm_status *s);

#ifdef __cplusplus
}
#endif
#endif
